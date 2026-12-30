package io.github.dragonscrownps3;

/** JNI bridge to port/deck_live.cpp, which reads the live hero record and
 * in-memory save slots from guest RAM. The returned int[] has:
 * flags, HP cur/max, MP cur/max, gold, level, skill points, story progress,
 * last stage id, uid — with flags bit 0 for live hero and bit 1 for live gold. */
final class DeckLive {
    static final int FLAG_HERO = 1;
    static final int FLAG_GOLD = 2;

    static final int IDX_FLAGS = 0;
    static final int IDX_HP_CUR = 1;
    static final int IDX_HP_MAX = 2;
    static final int IDX_MP_CUR = 3;
    static final int IDX_MP_MAX = 4;
    static final int IDX_GOLD = 5;
    static final int IDX_LEVEL = 6;
    static final int IDX_SKILL_POINTS = 7;
    static final int IDX_STORY = 8;
    static final int IDX_STAGE = 9;
    static final int IDX_UID = 10;

    static native void configure(String name, int uid, int classId, int version);
    static native int[] snapshot();

    private DeckLive() {
    }
}
