package io.github.dragonscrownps3;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.zip.CRC32;

/** Read-only view of Dragon's Crown's PS3 save (SAVE0.DAT, 0x20eb18 bytes).
 *
 * Our cellSaveData backend writes the game's plaintext blob unchanged: big-endian
 * header ("DCSD" at 4, layout version 36 or 38 at 8, CRC-32 over [4, EOF) at 0),
 * then three 0xaf8d4-byte DATA slots. Field offsets follow the published PS3/Pro
 * layout; multi-byte fields are big-endian, and the item definition bitfield is
 * the PS3 packing (definition above the low 7 flop bits). */
final class SaveData {
    static final int SIZE = 0x20EB18;

    private static final int SLOT_COUNT = 3;
    private static final int SLOT_STRIDE = 0xAF8D4;
    private static final int SLOT_STORAGE = 0xC0;
    private static final int STORAGE_COUNT = 500;
    private static final int SLOT_PLAY_TIME = 0xAF284;
    private static final int SLOT_GOLD = 0xAF288;
    private static final int SLOT_ACTIVE_UID = 0xAF234;
    private static final int ITEM_SIZE = 0x54;

    // Character fields, offsets in the record view whose base is 0xa400 in a slot.
    private static final int CHAR_VIEW = 0xA400;
    private static final int CHAR_COUNT = 16;
    private static final int CHAR_STRIDE = 0x21D0;
    private static final int CH_HP_CUR = 0xDC;
    private static final int CH_HP_MAX = 0xE0;
    private static final int CH_STRENGTH = 0xE8;
    private static final int CH_INTELLIGENCE = 0xEA;
    private static final int CH_DEXTERITY = 0xEC;
    private static final int CH_LUCK = 0xEE;
    private static final int CH_CONSTITUTION = 0xF0;
    private static final int CH_MAGIC_RESISTANCE = 0xF2;
    private static final int CH_SKILL_POINTS = 0xF4;
    private static final int CH_LEVEL = 0xF6;
    private static final int CH_CLASS = 0xF7;
    private static final int CH_STORY = 0x13F;
    private static final int CH_UID = 0x1E0;
    private static final int CH_NAME = 0x208;
    private static final int CH_NAME_BYTES = 8;
    private static final int CH_EQUIPMENT = 0x248;
    private static final int CH_EQUIPMENT_SETS = 9;
    private static final int CH_EQUIPMENT_ITEMS = 10;
    private static final int CH_EQUIPMENT_STRIDE = 0x354;
    private static final int CH_SKILLS = 0x2220;
    private static final int CH_SKILL_COUNT = 86;
    private static final int CH_CHALLENGES = 0x2284;
    private static final int CH_CHALLENGE_WORDS = 4;
    private static final int CH_LAST_STAGE = 0x229A;

    private static final int ITEM_BITS = 0x40;
    private static final int ITEM_DURABILITY = 0x44;
    private static final int ITEM_DURABILITY_MAX = 0x48;
    private static final int ITEM_LEVEL = 0x4E;
    private static final int ITEM_ATTACK_MIN = 0x50;
    private static final int ITEM_ATTACK_MAX = 0x51;
    private static final int ITEM_NAME_WORD = 0x52;
    private static final int ITEM_GRADE = 0x53;
    private static final int ITEM_EFFECTS = 8;
    private static final int ITEM_EFFECT_STRIDE = 8;
    private static final int NO_EFFECT = 0xFFFF;
    private static final int EMPTY_RECORD = 0xCCCCCCCC;

    final int version;
    final Slot[] slots;

    private SaveData(int version, Slot[] slots) {
        this.version = version;
        this.slots = slots;
    }

    Slot primarySlot() {
        Slot best = null;
        for (Slot slot : slots) {
            if (slot.present && (best == null || slot.playTime > best.playTime)) {
                best = slot;
            }
        }
        return best;
    }

    static SaveData read(File file) throws IOException {
        return parse(Files.readAllBytes(file.toPath()));
    }

    static SaveData parse(byte[] data) {
        if (data == null || data.length != SIZE) {
            throw new IllegalArgumentException("unexpected save size");
        }
        if (data[4] != 'D' || data[5] != 'C' || data[6] != 'S' || data[7] != 'D') {
            throw new IllegalArgumentException("missing DCSD header");
        }
        final int version = u32(data, 8);
        if (version != 36 && version != 38) {
            throw new IllegalArgumentException("unsupported save layout " + version);
        }
        final CRC32 crc = new CRC32();
        crc.update(data, 4, SIZE - 4);
        if (crc.getValue() != u32Long(data, 0)) {
            throw new IllegalArgumentException("save checksum mismatch");
        }
        final Slot[] slots = new Slot[SLOT_COUNT];
        for (int i = 0; i < SLOT_COUNT; i++) {
            slots[i] = parseSlot(data, i, version);
        }
        return new SaveData(version, slots);
    }

    private static Slot parseSlot(byte[] data, int slotIndex, int version) {
        final int base = slotIndex * SLOT_STRIDE;
        final int playTime = u32(data, base + SLOT_PLAY_TIME);
        final int gold = u32(data, base + SLOT_GOLD);
        final int activeUid = u32(data, base + SLOT_ACTIVE_UID);
        final Character[] characters = new Character[CHAR_COUNT];
        int count = 0;
        for (int i = 0; i < CHAR_COUNT; i++) {
            final int view = base + CHAR_VIEW + i * CHAR_STRIDE;
            if (u32(data, view) == EMPTY_RECORD || data[view + CH_NAME] == 0) {
                continue;
            }
            characters[i] = parseCharacter(data, view, i, version);
            count++;
        }
        final List<Item> storage = new ArrayList<>();
        for (int i = 0; i < STORAGE_COUNT; i++) {
            final Item item = readItem(data, base + SLOT_STORAGE + i * ITEM_SIZE);
            if (item != null) {
                storage.add(item);
            }
        }
        return new Slot(playTime != 0 || count > 0, playTime, gold, activeUid, characters,
                Collections.unmodifiableList(storage));
    }

    private static Character parseCharacter(byte[] data, int view, int index, int version) {
        int nameLength = 0;
        while (nameLength < CH_NAME_BYTES && data[view + CH_NAME + nameLength] != 0) {
            nameLength++;
        }
        final String name = new String(data, view + CH_NAME, nameLength, StandardCharsets.US_ASCII);
        final int[] skills = new int[CH_SKILL_COUNT];
        for (int i = 0; i < CH_SKILL_COUNT; i++) {
            skills[i] = data[view + CH_SKILLS + i] & 0xFF;
        }
        final Item[][] equipment = new Item[CH_EQUIPMENT_SETS][CH_EQUIPMENT_ITEMS];
        for (int set = 0; set < CH_EQUIPMENT_SETS; set++) {
            for (int item = 0; item < CH_EQUIPMENT_ITEMS; item++) {
                equipment[set][item] = readItem(data,
                        view + CH_EQUIPMENT + set * CH_EQUIPMENT_STRIDE + item * ITEM_SIZE);
            }
        }
        int lastStage = -1;
        if (version == 38) {
            final int raw = u16(data, view + CH_LAST_STAGE);
            if (raw != 0xFFFF) {
                lastStage = raw;
            }
        }
        return new Character(index, name,
                data[view + CH_CLASS] & 0xFF,
                (data[view + CH_LEVEL] & 0xFF) + 1,
                u16(data, view + CH_HP_CUR), u16(data, view + CH_HP_MAX),
                u16(data, view + CH_STRENGTH), u16(data, view + CH_INTELLIGENCE),
                u16(data, view + CH_DEXTERITY), u16(data, view + CH_LUCK),
                u16(data, view + CH_CONSTITUTION), u16(data, view + CH_MAGIC_RESISTANCE),
                u16(data, view + CH_SKILL_POINTS),
                data[view + CH_STORY] & 0xFF,
                u32(data, view + CH_UID),
                lastStage,
                skills,
                challengeWords(data, view + CH_CHALLENGES),
                equipment);
    }

    private static int[] challengeWords(byte[] data, int base) {
        final int[] words = new int[CH_CHALLENGE_WORDS];
        for (int i = 0; i < words.length; i++) {
            words[i] = u32(data, base + i * 4);
        }
        return words;
    }

    /** Empty item records have definition 0. The definition is the PS3 packing:
     * bits 7..31, with the effect count in bits 3..6 and three flags in 0..2. */
    private static Item readItem(byte[] data, int base) {
        if (base < 0 || base + ITEM_SIZE > data.length) {
            return null;
        }
        final int raw = u32(data, base + ITEM_BITS);
        final int definition = (raw >>> 7) & 0x1FFFFFF;
        if (definition == 0) {
            return null;
        }
        final int effectCount = (raw >>> 3) & 0xF;
        final List<Effect> effects = new ArrayList<>(effectCount);
        for (int i = 0; i < ITEM_EFFECTS && effects.size() < effectCount; i++) {
            final int at = base + i * ITEM_EFFECT_STRIDE;
            final int id = u16(data, at);
            if (id != NO_EFFECT) {
                effects.add(new Effect(id, u16(data, at + 2), f32(data, at + 4)));
            }
        }
        return new Item(definition,
                raw & 0x7,
                u32Long(data, base + ITEM_DURABILITY), u32Long(data, base + ITEM_DURABILITY_MAX),
                (data[base + ITEM_LEVEL] & 0xFF) + 1,
                data[base + ITEM_ATTACK_MIN] & 0xFF, data[base + ITEM_ATTACK_MAX] & 0xFF,
                data[base + ITEM_NAME_WORD] & 0xFF, data[base + ITEM_GRADE] & 0xFF,
                Collections.unmodifiableList(effects));
    }

    static final class Slot {
        final boolean present;
        final int playTime;
        final int gold;
        final int activeUid;
        final Character[] characters;
        final List<Item> storage;

        Slot(boolean present, int playTime, int gold, int activeUid,
             Character[] characters, List<Item> storage) {
            this.present = present;
            this.playTime = playTime;
            this.gold = gold;
            this.activeUid = activeUid;
            this.characters = characters;
            this.storage = storage;
        }

        Character activeCharacter() {
            if (activeUid != -1) {
                for (Character character : characters) {
                    if (character != null && character.uid == activeUid) {
                        return character;
                    }
                }
            }
            for (Character character : characters) {
                if (character != null) {
                    return character;
                }
            }
            return null;
        }
    }

    static final class Character {
        final int index;
        final String name;
        final int classId;
        final int level;
        final int hpCurrent;
        final int hpMax;
        final int strength;
        final int intelligence;
        final int dexterity;
        final int luck;
        final int constitution;
        final int magicResistance;
        final int skillPoints;
        final int storyProgress;
        final int uid;
        final int lastStageId;
        final int[] skillLevels;
        final int[] challengeWords;
        final Item[][] equipment;

        Character(int index, String name, int classId, int level,
                  int hpCurrent, int hpMax,
                  int strength, int intelligence, int dexterity, int luck,
                  int constitution, int magicResistance, int skillPoints,
                  int storyProgress, int uid, int lastStageId,
                  int[] skillLevels, int[] challengeWords,
                  Item[][] equipment) {
            this.index = index;
            this.name = name;
            this.classId = classId;
            this.level = level;
            this.hpCurrent = hpCurrent;
            this.hpMax = hpMax;
            this.strength = strength;
            this.intelligence = intelligence;
            this.dexterity = dexterity;
            this.luck = luck;
            this.constitution = constitution;
            this.magicResistance = magicResistance;
            this.skillPoints = skillPoints;
            this.storyProgress = storyProgress;
            this.uid = uid;
            this.lastStageId = lastStageId;
            this.skillLevels = skillLevels;
            this.challengeWords = challengeWords;
            this.equipment = equipment;
        }

        int completedChallengeCount() {
            int total = 0;
            for (int word : challengeWords) {
                total += Integer.bitCount(word);
            }
            return total;
        }

        /** Numeric bit order across the four big-endian words (word i/32, bit i%32). */
        boolean challengeCompleted(int index) {
            return index >= 0 && index < 50
                    && ((challengeWords[index >>> 5] >>> (index & 31)) & 1) != 0;
        }
    }

    static final class Item {
        final int definition;
        final int flags;
        final long durability;
        final long durabilityMax;
        final int level;
        final int attackMin;
        final int attackMax;
        final int nameWord;
        final int grade;
        final List<Effect> effects;

        Item(int definition, int flags, long durability, long durabilityMax, int level,
             int attackMin, int attackMax, int nameWord, int grade, List<Effect> effects) {
            this.definition = definition;
            this.flags = flags;
            this.durability = durability;
            this.durabilityMax = durabilityMax;
            this.level = level;
            this.attackMin = attackMin;
            this.attackMax = attackMax;
            this.nameWord = nameWord;
            this.grade = grade;
            this.effects = effects;
        }
    }

    static final class Effect {
        final int id;
        final int extra;
        final float value;

        Effect(int id, int extra, float value) {
            this.id = id;
            this.extra = extra;
            this.value = value;
        }
    }

    private static int u16(byte[] data, int off) {
        return ((data[off] & 0xFF) << 8) | (data[off + 1] & 0xFF);
    }

    private static int u32(byte[] data, int off) {
        return ((data[off] & 0xFF) << 24)
                | ((data[off + 1] & 0xFF) << 16)
                | ((data[off + 2] & 0xFF) << 8)
                | (data[off + 3] & 0xFF);
    }

    private static long u32Long(byte[] data, int off) {
        return u32(data, off) & 0xFFFFFFFFL;
    }

    private static float f32(byte[] data, int off) {
        return Float.intBitsToFloat(u32(data, off));
    }
}
