/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the sequencer through the browser emulator's button/key/encoder API.
 * Each named scenario runs in a fresh process. Gestures use the same inputs
 * as cf_headless.c; migration seeds legacy flash before boot and edits RAM.
 * See .github/workflows/check.yml for the build and scenario list. */
#include <stdint.h>
static int test_flash_erase(uint32_t off);
static int test_flash_program(uint32_t off, const void *src, uint32_t n);
#define EMU_FLASH_ERASE test_flash_erase
#define EMU_FLASH_PROGRAM test_flash_program
#include "../tools/emu/web/emu_web.c"

static unsigned test_checks, test_failed;
static uint32_t test_buttons;
#define CHECK(condition, message) do { \
    test_checks++; \
    if (!(condition)) { \
        test_failed++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, message); \
    } \
} while (0)

static unsigned flash_erases, flash_programs, flash_objects[OBJ_COUNT];
static void flash_count(uint32_t off)
{
    for (unsigned obj = 0; obj < OBJ_COUNT; obj++)
        if ((off & ~4095u) == st_sector(obj, 0) || (off & ~4095u) == st_sector(obj, 1))
            flash_objects[obj]++;
}
static int test_flash_erase(uint32_t off)
{
    off &= ~4095u;
    if (off >= sizeof emu_flash) return -8;
    flash_erases++; flash_count(off);
    emu_stall_blocks += (EMU_ERASE_MS * 44100u / 1000u + HALF_FRAMES - 1u) / HALF_FRAMES;
    st_holes += (uint32_t)audio_loud(); emu_stalls++;
    memset(emu_flash + off, 255, 4096); emu_flash_sync(off, 4096);
    return 0;
}
static int test_flash_program(uint32_t off, const void *src, uint32_t n)
{
    if (off > sizeof emu_flash || n > sizeof emu_flash - off || (off & 255u) + n > 256u) return -8;
    flash_programs++; flash_count(off);
    for (unsigned i = 0; i < n; i++) emu_flash[off + i] &= ((const uint8_t *)src)[i];
    emu_flash_sync(off, n);
    return 0;
}

/* Seed the actual pre-boot image, including a nonzero 256-byte sound-log entry.
 * Direct fixture construction must not use today's 512-byte writer. */
static struct {
    uint32_t magic, size, check;
    sq_song_t song;
    sq_pat6_t pat[SQ_NPAT];
} migration_old;
static uint8_t migration_bytes[SQ_STORE6_SIZE];
static unsigned migration_npat, migration_stride;
static struct {
    uint32_t magic;
    uint8_t npat, ntrk, rsv[2];
    cf_sref_t r[SQ_NPAT][CFPS_LEGACY_PARTS];
    uint32_t check;
} migration_sounds;
static void migration_entry(unsigned obj, unsigned entry, const void *data, unsigned n)
{
    st_hdr_t h;
    unsigned base = st_sector(obj, 0), head = entry ? 256u + entry * 256u : 0u;
    unsigned body = entry ? head + sizeof h : 256u;
    memset(&h, 255, sizeof h);
    h.magic = ST_MAGIC; h.type = obj; h.slot = 0; h.seq = entry + 1; h.len = n;
    h.rsv[0] = entry ? entry : 0xffffffffu;
    h.crc = st_crc32(data, n); h.hcrc = st_crc32(&h, sizeof h - 4);
    memcpy(web_stage + base + head, &h, sizeof h);
    memcpy(web_stage + base + body, data, n);
}
static void seed_migration(unsigned mute, unsigned npat, unsigned stride)
{
    memset(web_stage, 255, sizeof web_stage); web_flash_stage_len(sizeof web_stage);
    migration_npat = npat;
    migration_stride = stride;
    migration_old.magic = stride == SQ_PAT5 ? SQ_MAGIC5 : SQ_MAGIC6;
    migration_old.size = SQ_PAT_OFFSET + npat * stride;
    migration_old.song.mute = mute;
    migration_old.song.n = 2;
    migration_old.song.pat[0] = 2;
    migration_old.song.pat[1] = (uint8_t)(npat - 1);
    for (unsigned i = 0; i < npat; i++) {
        sq_pat6_t *p = &migration_old.pat[i];
        p->bars = 2;
        p->follow = 1;
        p->arp = 1u << SQ_LAYER1;
        p->mute = 1u << SQ_DRUMS;
        for (unsigned t = 0; t < SQ_LEGACY_TRACKS; t++) {
            p->ts[t] = t == SQ_LAYER1;
            p->tb[t] = 2;
            memset(p->steps[t], SQ_KDEF, SQ_BARS);
        }
        p->hit[i][0] = 1u << i;
        p->dlev[i] = 52;
        p->dkit[i] = 4;
        p->ev[0] = (sq_ev_t){.trk = SQ_LAYER1, .bar = 1, .pos = 12, .n = 2, .note = {60, 67}, .len = 12};
        p->nev = 1;
        memcpy(migration_bytes + SQ_PAT_OFFSET + i * stride, p, stride);
    }
    const unsigned song_off = __builtin_offsetof(sq_store_t, song);
    memcpy(migration_bytes, &migration_old, SQ_PAT_OFFSET);
    migration_old.check = cfs_fnv(migration_bytes + song_off, migration_old.size - song_off);
    memcpy(migration_bytes, &migration_old, SQ_PAT_OFFSET);
    for (unsigned k = 0; k * SQ_CHUNK < migration_old.size; k++) {
        unsigned n = migration_old.size - k * SQ_CHUNK;
        if (n > SQ_CHUNK) n = SQ_CHUNK;
        migration_entry(sq_chunk_obj(k), 0, migration_bytes + k * SQ_CHUNK, n);
    }
    if (npat == SQ_OLD_NPAT) {
        uint8_t stale[SQ_CHUNK]; memset(stale, 0xa5, sizeof stale);
        migration_entry(sq_chunk_obj(6), 0, stale, sq_chunk_len(6));
    }
    migration_sounds.magic = CFPS_MAGIC;
    migration_sounds.npat = (uint8_t)npat;
    migration_sounds.ntrk = CFPS_LEGACY_PARTS;
    unsigned sound_size = CFPS_SIZE(npat, CFPS_LEGACY_PARTS);
    uint8_t raw[CFPS_V8_SIZE];
    memcpy(raw, &migration_sounds, sound_size - 4);
    uint32_t check = cfs_fnv(raw, sound_size - 4);
    memcpy(raw + sound_size - 4, &check, 4);
    if (npat == SQ_OLD_NPAT)
        migration_entry(OBJ_CFPSND, 0, raw, sound_size);
    migration_sounds.r[npat - 1][1].own = 1; migration_sounds.r[npat - 1][1].kind = PK_INIT;
    memcpy(raw, &migration_sounds, sound_size - 4);
    check = cfs_fnv(raw, sound_size - 4);
    memcpy(raw + sound_size - 4, &check, 4);
    migration_entry(OBJ_CFPSND, npat == SQ_OLD_NPAT, raw, sound_size);
    cs_defaults(&cs);
    cs.snd[0] = cs.snd[1] = cs.snd_layer = 0;
    cs.boot_sound = cs.glide_ms = cs.env_link = 0;
    cs.resume = CF_RESUME_ON;
    cs.mark = 0;                                  /* exercise settings normalization too */
    cf_settings_record();
    cf_rec.size = __builtin_offsetof(cf_set_t, snd_layer2);
    cf_rec.check = cfs_fnv(&cf_rec.s, cf_rec.size);
    migration_entry(CF_SET_OBJ, 0, &cf_rec, __builtin_offsetof(cf_rec_t, s) + cf_rec.size);
}

static void check_migration_patterns(void)
{
    static const sq_pat_t empty;
    for (unsigned i = 0; i < migration_npat; i++) {
        const sq_pat6_t *old = &migration_old.pat[i];
        const sq_pat_t *p = &sq_st.pat[i];
        unsigned mute = migration_old.song.mute & SQ_MUTE_OWN ? old->mute : migration_old.song.mute;
        CHECK(p->bars == old->bars && p->follow == old->follow && p->arp == old->arp && p->mute == mute,
              "existing bar, key, arp and mute settings survive migration");
        CHECK(!memcmp(p->ts, old->ts, sizeof old->ts) && !memcmp(p->tb, old->tb, sizeof old->tb) &&
              !memcmp(p->steps, old->steps, sizeof old->steps), "all four existing grids are preserved");
        CHECK(p->nev == old->nev && !memcmp(p->ev, old->ev, sizeof old->ev) && !memcmp(p->hit, old->hit, sizeof old->hit),
              "LAYER 1 events and drum hits are preserved byte for byte");
        CHECK(p->dkit[i] == 4 && p->dlev[i] == (migration_stride == SQ_PAT5 ? 100 : 52),
              "drum kit and legacy volume semantics are preserved");
        CHECK(p->ts[SQ_LAYER2] == old->ts[SQ_LAYER1] && p->tb[SQ_LAYER2] == old->tb[SQ_LAYER1] && !sq_count(p, SQ_LAYER2),
              "new track inherits a usable grid and begins empty");
    }
    for (unsigned i = migration_npat; i < SQ_NPAT; i++)
        CHECK(!memcmp(&sq_st.pat[i], &empty, sizeof empty), "absent patterns stay empty despite stale flash");
}
static void check_migration_ram(void)
{
    check_migration_patterns();
    CHECK(sq_st.magic == SQ_MAGIC && sq_st.size == sizeof sq_st &&
          sq_st.check == cfs_fnv(&sq_st.song, sizeof sq_st - __builtin_offsetof(sq_store_t, song)),
          "RAM migration has new magic, size and consistent checksum");
    CHECK(sq_st.song.n == 2 && sq_st.song.pat[0] == 2 && sq_st.song.pat[1] == migration_npat - 1,
          "SONG preserves the original pattern order");
    CHECK(!sq_dirty, "migration alone does not schedule a sequence save");
    CHECK(cs.level_layer2 == 104 && cs.ch_layer2 == 3 && !cs.layer_arp_own, "legacy settings default the new layer");
    for (unsigned k = 0; k < SQ_NCHUNK; k++) {
        unsigned n = sq_chunk_len(k), off = k * SQ_CHUNK;
        int same = off + n <= migration_old.size && !memcmp((uint8_t *)&sq_st + off, migration_bytes + off, n);
        CHECK((sq_saved[k] == cfs_fnv((uint8_t *)&sq_st + off, n)) == same, "saved hashes match actual unchanged bytes only");
    }
    for (unsigned i = 0; i < SQ_NPAT; i++) {
        CHECK(!memcmp(cfps.r[i], migration_sounds.r[i], sizeof migration_sounds.r[i]), "legacy pattern sound row preserved");
        CHECK(!cfps.r[i][CF_PART_LAYER2].own, "new layer defaults to HOME in every pattern");
    }
    CHECK(cfps_valid(&cfps), "migrated sound references have a valid RAM checksum");
}
static void check_migration(void)
{
    web_step(60000);
    check_migration_ram();
    if (flash_erases || flash_programs)
        for (unsigned obj = 0; obj < OBJ_COUNT; obj++)
            if (flash_objects[obj]) fprintf(stderr, "boot wrote object %u: %u operations\n", obj, flash_objects[obj]);
    CHECK(!flash_erases && !flash_programs, "old-store boot and 60 seconds idle perform zero erases/programs");
    CHECK(!memcmp(emu_flash, web_stage, sizeof emu_flash), "power loss before first edit leaves entire old flash unchanged");
    /* Discard migrated RAM and storage caches as on power loss; run the same
     * boot loaders again against the untouched old image, without a flush. */
    memset(&sq_st, 0xa5, sizeof sq_st); memset(&cfps, 0xa5, sizeof cfps);
    memset(sq_saved, 0, sizeof sq_saved); memset(st_blank, 0, sizeof st_blank);
    sq_dirty = 0; st_older_stride = 0;
    CHECK(cf_settings_load(), "settings remain readable after power loss");
    sq_load(); cfps_load();
    check_migration_ram();
    web_step(3000);
    CHECK(!flash_erases && !flash_programs, "second boot migrates again without writing");
    unsigned pending = 0;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        if (sq_saved[k] != cfs_fnv((uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k))) pending |= 1u << k;
    sq_st.pat[2].hit[0][0] ^= 1u; sq_touch();
    unsigned edited = ((uint8_t *)&sq_st.pat[2].hit[0][0] - (uint8_t *)&sq_st) / SQ_CHUNK;
    CHECK(edited > 0 && edited < SQ_NCHUNK && sq_chunk_len(edited) > 0,
          "fixture edits a valid sequence chunk separate from the header");
    unsigned written = pending | 1u | (1u << edited);
    web_step(4000);
    CHECK(!sq_dirty && flash_programs, "first real edit completes normal autosave");
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        CHECK(!!flash_objects[sq_chunk_obj(k)] == !!(written & (1u << k)),
              "autosave writes only edited chunk plus chunks changed by migration");
    static sq_store_t disk;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        CHECK(st_load(sq_chunk_obj(k), (uint8_t *)&disk + k * SQ_CHUNK, sq_chunk_len(k)) == (int)sq_chunk_len(k),
              "saved chunks have new format lengths");
    CHECK(!memcmp(&disk, &sq_st, sizeof disk), "stored new-format bytes and checksum equal edited RAM");
    migration_old.pat[2].hit[0][0] ^= 1u;
    memset(&sq_st, 0xa5, sizeof sq_st); sq_load();
    check_migration_patterns();
    CHECK(sq_st.size == sizeof sq_st && sq_st.check == disk.check, "new-format reload accepts stored checksum");
    CHECK(!flash_objects[OBJ_CFPSND], "sequence edit does not rewrite unchanged pattern sounds");
    cfps.r[0][CF_PART_LAYER2] = migration_sounds.r[migration_npat - 1][1];
    web_step(4000);
    cfps_rec_t sounds;
    CHECK(st_load(OBJ_CFPSND, &sounds, sizeof sounds) == sizeof sounds && cfps_valid(&sounds) && !st_older_stride,
          "first sound edit converts the old log to the selected profile's stride");
    CHECK(sounds.r[0][CF_PART_LAYER2].own && sounds.r[migration_npat - 1][1].own && !sounds.r[9][CF_PART_LAYER2].own,
          "sound migration keeps the new layer edit and old pattern references");
    if (!test_failed) printf("MIGRATION boot_erases=0 boot_programs=0 saved_mask=0x%02x power_cut=readable\n", written);
}

static void hold_button(unsigned button, int down)
{
    if (down)
        test_buttons |= 1u << button;
    else
        test_buttons &= ~(1u << button);
    web_buttons(test_buttons);
    web_step(20);
}

static void tap_button(unsigned button)
{
    hold_button(button, 1);
    web_step(40);
    hold_button(button, 0);
    web_step(40);
}

static void turn_knob(unsigned knob, int steps)
{
    web_enc((int)knob, steps);
    web_step(40);
}

static void tap_key(unsigned key)
{
    web_keys(1u << key);
    web_step(20);
    web_keys(0);
    web_step(20);
}

static void undo_or_redo(void)
{
    hold_button(EMU_B_REC, 1);
    web_step(1300);
    hold_button(EMU_B_REC, 0);
    web_step(200);
}

static void open_rhythm_page(void)
{
    tap_button(EMU_B_HOME);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 1);
    tap_button(EMU_B_SEQ);
    CHECK(cu.scr == SCR_DRUM, "rhythm page opened");
}

static void check_rhythm_copy(unsigned target, int cancel_button)
{
    sq_pat_t before[SQ_NPAT], copied;
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_EDIT);
    tap_key(7);                                  /* C4 */
    web_step(800);
    CHECK(sq_st.pat[0].nev == 1, "A contains the chord played in its editor");
    tap_button(EMU_B_SAVE);
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, 1);
    hold_button(EMU_B_OCTUP, 0);
    web_step(800);
    CHECK(squ.pat == 1 && sq_st.pat[1].nev == 1, "A copied to B, B selected");
    memcpy(before, sq_st.pat, sizeof before);

    open_rhythm_page();
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, (int)target + 1);
    CHECK(dmc.on && dmc.tgt == target, "rhythm copy chose the requested target");
    if (cancel_button >= 0)
        tap_button((unsigned)cancel_button);
    hold_button(EMU_B_OCTUP, 0);
    web_step(800);
    if (cancel_button >= 0) {
        CHECK(!memcmp(before, sq_st.pat, sizeof before), "cancelled copy preserves every pattern");
        undo_or_redo();
        CHECK(!sq_has(1) && !memcmp(&before[0], &sq_st.pat[0], sizeof before[0]),
              "cancelled copy preserves the preceding A-to-B undo action");
        return;
    }

    CHECK(sq_drums(&sq_st.pat[target]), "rhythm copied into the target");
    CHECK(sq_st.pat[target].nev == before[target].nev &&
          !memcmp(sq_st.pat[target].ev, before[target].ev, before[target].nev * sizeof before[target].ev[0]),
          "rhythm copy preserves the target's notes");
    for (unsigned i = 0; i < SQ_NPAT; i++)
        if (i != target)
            CHECK(!memcmp(&before[i], &sq_st.pat[i], sizeof before[i]), "copy preserves other patterns");
    copied = sq_st.pat[target];
    undo_or_redo();
    CHECK(!memcmp(before, sq_st.pat, sizeof before), "undo restores every pattern to before the rhythm copy");
    undo_or_redo();
    CHECK(!memcmp(&copied, &sq_st.pat[target], sizeof copied), "redo restores the copied rhythm exactly");
    for (unsigned i = 0; i < SQ_NPAT; i++)
        if (i != target)
            CHECK(!memcmp(&before[i], &sq_st.pat[i], sizeof before[i]), "undo/redo preserves other patterns");
}

enum { CHANGE_BARS, CHANGE_POSITION, CHANGE_DRUM };
static void check_clear_cue(unsigned change)
{
    sq_pat_t before, cleared;
    open_rhythm_page();
    tap_button(EMU_B_EDIT);
    CHECK(cu.scr == SCR_SQED && squ.trk == SQ_DRUMS && squ.lane == 0, "Kick editor opened");
    turn_knob(EMU_E_K3, 1);                        /* two active bars */
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, 1);                    /* copy the rhythm's bar into bar 2 */
    hold_button(EMU_B_OCTUP, 0);
    turn_knob(EMU_E_SELECT, -1);
    turn_knob(EMU_E_K3, -1);                       /* bar 2 stays stored outside the one-bar window */
    web_step(800);
    before = sq_st.pat[0];
    CHECK(before.hit[0][0] && before.hit[0][1] && before.hit[1][0] && before.hit[1][1],
          "both bars contain Kick and Snare hits before clearing");
    hold_button(EMU_B_SEL, 1);
    web_step(650);
    CHECK(cu.pop == POP_MSG && str_eq(cu.msg, "let go: clear Kick, bar 1\nturn [SELECT]: erase"),
          "initial cue names Kick in bar 1");

    unsigned lane = 0, first = 0, end = 1;
    const char *expected;
    if (change == CHANGE_BARS) {
        turn_knob(EMU_E_K3, 1);
        end = 2;
        expected = "let go: clear Kick, bars 1-2\nturn [SELECT]: erase";
    } else if (change == CHANGE_POSITION) {
        turn_knob(EMU_E_K4, 1);
        first = 1;
        end = 2;
        expected = "let go: clear Kick, bar 2\nturn [SELECT]: erase";
    } else {
        tap_key(3);                               /* G#3, the Snare key */
        lane = 1;
        expected = "let go: clear Snare, bar 1\nturn [SELECT]: erase";
    }
    web_step(150);
    CHECK(squ.lane == lane && sq_ts(sq_cur(), SQ_DRUMS) == first &&
          sq_tbars(sq_cur(), SQ_DRUMS) == end - first, "input changed the actual clear scope");
    CHECK(cu.pop == POP_MSG && str_eq(cu.msg, expected), "held SEL cue follows the new clear scope");
    CHECK(!memcmp(before.hit, sq_st.pat[0].hit, sizeof before.hit), "holding SEL has not cleared any hits");
    hold_button(EMU_B_SEL, 0);
    web_step(200);
    for (unsigned l = 0; l < SQ_NLANE; l++)
        for (unsigned b = 0; b < SQ_BARS; b++) {
            uint32_t want = l == lane && b >= first && b < end ? 0 : before.hit[l][b];
            CHECK(sq_st.pat[0].hit[l][b] == want, "release clears exactly the announced drum and bars");
        }
    cleared = sq_st.pat[0];
    undo_or_redo();
    CHECK(!memcmp(before.hit, sq_st.pat[0].hit, sizeof before.hit), "undo restores all drum hits");
    undo_or_redo();
    CHECK(!memcmp(&cleared, &sq_st.pat[0], sizeof cleared), "redo restores the clear and its range");
}

/* I/J use the same physical controls, undo and idle autosave as A..H. */
static void check_ten_patterns(void)
{
    sq_pat_t saved[2];
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 8);
    CHECK(cu.scr == SCR_SQ && squ.pat == 8, "SELECT reaches I");
    for (unsigned p = 8; p < 10; p++) {
        CHECK(squ.pat == p && sq_empty(&sq_st.pat[p]), "new pattern starts empty");
        tap_button(EMU_B_EDIT);
        tap_key(7 + (p - 8) * 2);
        turn_knob(EMU_E_K3, -3);
        web_step(800);
        CHECK(sq_st.pat[p].nev == 1, "a chord is recorded in I/J");
        tap_button(EMU_B_SAVE);
        if (p == 8) turn_knob(EMU_E_SELECT, 1);
    }
    CHECK(squ.pat == 9, "SELECT reaches J after I");
    /* A separate mute action, then undo and redo without changing its notes. */
    web_step(800);
    turn_knob(EMU_E_K4, 1);
    web_step(800);
    CHECK(sq_st.pat[9].mute & 1u, "J can be muted");
    undo_or_redo();
    CHECK(!(sq_st.pat[9].mute & 1u) && sq_st.pat[9].nev == 1, "J undo preserves notes");
    undo_or_redo();
    CHECK(sq_st.pat[9].mute & 1u, "J redo restores mute");
    undo_or_redo();
    web_step(8000);
    CHECK(!sq_dirty, "idle Autosave completed without a backup LIST");
    saved[0] = sq_st.pat[8]; saved[1] = sq_st.pat[9];
    sq_defaults(); sq_load();
    CHECK(!memcmp(saved, &sq_st.pat[8], sizeof saved), "I and J survive a save and reload");
    for (unsigned p = 8; p < 10; p++) {
        cs.resume = CF_RESUME_ON | p;
        sqk.last = 0xff; sq_resume();
        CHECK(sqk.last == p, "power-on resume keeps I/J without truncation");
    }
    turn_knob(EMU_E_SELECT, 1);
    CHECK(squ.pat == SQ_SONGPG, "SELECT reaches SONG after J");
    unsigned upper = 0;
    for (unsigned key = 0; key < CF_NKEYS; key++) {
        if (!cf_key_is_upper((int)key)) continue;
        if (upper == 8 || upper == 9) tap_key(key);
        upper++;
    }
    CHECK(sq_st.song.n == 2 && sq_st.song.pat[0] == 8 && sq_st.song.pat[1] == 9,
          "ninth and tenth upper keys append I and J in order");
    upper = 0;
    for (unsigned key = 0; key < CF_NKEYS; key++) {
        if (!cf_key_is_upper((int)key)) continue;
        cf_keycap_t cap = {0};
        CHECK(sq_keycap((int)key, &cap), "song owns its upper keys");
        if (upper == 8) CHECK(cap.top[0] == 'I' && cap.style == KC_BTN, "I key has a filled pattern");
        if (upper == 9) CHECK(cap.top[0] == 'J' && cap.style == KC_ON, "J in the frame is lit");
        if (upper == 0) CHECK(cap.style == KC_OFF, "empty A key stays dark");
        upper++;
    }
    turn_knob(EMU_E_ALGO, -1);
    tap_button(EMU_B_PLAY);
    CHECK(sqp.song && sqp.pat == 8, "song starts playing I");
    for (unsigned i = 0; i < 200 && sqp.pat == 8; i++) web_step(50);
    CHECK(sqp.song && sqp.pat == 9, "song advances to J");
    tap_button(EMU_B_PLAY);
    web_step(8000);
    sq_defaults(); sq_load();
    CHECK(sq_st.song.n == 2 && sq_st.song.pat[0] == 8 && sq_st.song.pat[1] == 9,
          "song containing I/J survives Autosave and reload");
}

static void check_five_tracks(void)
{
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_ALGO, 2);
    CHECK(squ.trk == SQ_LAYER1, "ALGORITHM reaches LAYER 1 after Bass");
    turn_knob(EMU_E_K1, -6);
    turn_knob(EMU_E_K2, 1);
    tap_button(EMU_B_EDIT);
    tap_key(20);                                 /* C#5 selects the major chord form */
    tap_key(7);
    CHECK(sq_count(sq_cur(), SQ_LAYER1) == 1, "keys write a LAYER 1 event");
    tap_button(EMU_B_SAVE);
    turn_knob(EMU_E_ALGO, 1);
    CHECK(squ.trk == SQ_LAYER2 && cfp_cp == CF_PART_LAYER2, "LAYER 2 has a separate selectable row and live part");
    turn_knob(EMU_E_K1, -1);
    turn_knob(EMU_E_K2, 3);
    CHECK(cs.level_layer == 92 && cs.level_layer2 == 102 &&
          trk[CF_PART_LAYER1].p[P_LEVEL] == 92 && trk[CF_PART_LAYER2].p[P_LEVEL] == 102,
          "each layer's volume reaches only its own mixer part");
    CHECK(cfps.r[0][CF_PART_LAYER1].own && cfps.r[0][CF_PART_LAYER2].own &&
          !str_eq(cf_snd[CF_PART_LAYER1].name, cf_snd[CF_PART_LAYER2].name),
          "the layers keep different pattern instruments");
    tap_button(EMU_B_EDIT);
    tap_key(9);
    CHECK(sq_count(sq_cur(), SQ_LAYER2) == 1, "keys write a separate LAYER 2 event");
    int a = sq_at(sq_cur(), SQ_LAYER1, 0, 0), b = sq_at(sq_cur(), SQ_LAYER2, 0, 0);
    CHECK(a >= 0 && b >= 0 && sq_cur()->ev[a].n > 1 && sq_cur()->ev[b].n > 1 &&
          sq_cur()->ev[a].note[0] != sq_cur()->ev[b].note[0], "the two recorded chords have independent notes");
    if (a < 0 || b < 0) return;
    tap_button(EMU_B_ARP);
    CHECK(sq_cur()->arp == (1u << SQ_LAYER2), "ARP toggles LAYER 2 only");
    hold_button(EMU_B_EDIT, 1);
    tap_button(EMU_B_ARP);
    hold_button(EMU_B_EDIT, 0);
    CHECK(cu.scr == SCR_ARP && sq_arp_edit, "EDIT + ARP opens the selected layer's settings");
    turn_knob(EMU_E_K2, 1);
    turn_knob(EMU_E_K4, 1);
    CHECK(cs.layer_arp_own == 2 && cs.layer_arp[1].mode == CF_ARP_DOWN && cs.arp.mode == CF_ARP_UP &&
          cs.layer_arp[1].rate == cs.arp.rate + 1, "LAYER 2 has an independent ARP mode and rate");
    tap_button(EMU_B_ARP);
    CHECK(cu.scr == SCR_SQED && squ.trk == SQ_LAYER2 && !sq_arp_edit, "ARP settings return to the LAYER 2 editor");
    tap_button(EMU_B_SAVE);
    turn_knob(EMU_E_ALGO, 1);
    CHECK(squ.trk == SQ_DRUMS, "DRUMS remains selectable after both layers");
    turn_knob(EMU_E_ALGO, -1);

    /* A sustained chord on each layer, plus explicit bass and drum steps on
     * the same downbeat. Use the same pitches on both layers to catch leaks. */
    sq_pat_t *p = sq_cur();
    p->follow = 0;
    p->ev[b] = p->ev[a];
    p->ev[b].trk = SQ_LAYER2;
    p->ev[a].len = p->ev[b].len = SQ_U;
    p->arp = 0;
    sq_put(p, &(sq_ev_t){.trk = SQ_CHORDS, .n = 3, .note = {60, 64, 67}, .len = SQ_U, .rootkey = 0xff});
    sq_put(p, &(sq_ev_t){.trk = SQ_BASS, .n = 1, .note = {36}, .len = SQ_U, .rootkey = 0xff});
    p->hit[0][0] = 1;
    for (unsigned t = 0; t < SQ_NTRK; t++)
        p->tb[t] = 1;
    uint8_t shared = p->ev[a].note[0];
    tap_button(EMU_B_PLAY);
    CHECK(sqp.on, "PLAY starts the five-track pattern");
    for (unsigned t = 0; t < SQ_NTRK; t++)
        CHECK(trk[SQ_PART[t]].peak > 0 && sqp.lit[t] == 0, "each track independently renders its downbeat");
    CHECK(sqp_holds(CF_PART_LAYER1, shared) && sqp_holds(CF_PART_LAYER2, shared), "both layers hold the same MIDI pitch");
    turn_knob(EMU_E_K4, 1);
    CHECK(p->mute == (1u << SQ_LAYER2) && !sqp_holds(CF_PART_LAYER2, shared) && sqp_holds(CF_PART_LAYER1, shared),
          "muting LAYER 2 releases its pitch while LAYER 1 keeps it");
    tap_button(EMU_B_PLAY);

    turn_knob(EMU_E_K4, -1);
    p->arp = (1u << SQ_LAYER1) | (1u << SQ_LAYER2);
    tap_button(EMU_B_PLAY);
    web_step(500);
    CHECK(cfa_sq[1].n && cfa_sq[2].n && cfa_sq[1].mode == CF_ARP_UP && cfa_sq[2].mode == CF_ARP_DOWN &&
          cfa_sq[1].idx < cfa_sq[2].idx, "both arpeggiators run at their own rate and mode");
    turn_knob(EMU_E_K4, 1);
    CHECK(cfa_sq[1].n && !cfa_sq[2].n, "MUTE stops only LAYER 2's arpeggiator");
    tap_button(EMU_B_PLAY);
    CHECK(!cfa_sq[1].n && !cfa_sq[2].n && !sqp.layer[0].n && !sqp.layer[1].n, "Stop clears both layers");

    web_step(8000);
    sq_load();
    cfps_load();
    CHECK(cf_settings_load() && cs.level_layer == 92 && cs.level_layer2 == 102 && cs.layer_arp_own == 2,
          "layer levels and ARP settings survive a settings reload");
    CHECK(sq_count(sq_cur(), SQ_LAYER1) == 1 && sq_count(sq_cur(), SQ_LAYER2) == 1 &&
          sq_cur()->mute == (1u << SQ_LAYER2) && cfps.r[0][CF_PART_LAYER2].own,
          "both layers, mute and the pattern instrument survive autosave");
}

#ifdef CF_WEB_16
static void check_sixteen_tracks(void)
{
    const uint32_t last = SQ_NTRK - 1u, part = SQ_PART[last];
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_ALGO, 3);
    CHECK(squ.trk == SQ_DRUMS, "DRUMS stays directly after LAYER 1 in the browser list");
    turn_knob(EMU_E_ALGO, (int)last - SQ_DRUMS);
    CHECK(squ.trk == last && squ.list_first == SQ_NTRK - 5u, "the LCD scrolls to the LAYER 13 row");
    turn_knob(EMU_E_K1, -3);
    turn_knob(EMU_E_K2, 1);
    CHECK(*cs_level(part) == 98 && cs.level_layer == 104 && cfps.r[0][part].own, "volume and instrument belong to LAYER 13");
    tap_button(EMU_B_EDIT);
    tap_key(20);
    tap_key(7);
    CHECK(cfp_cp == part && sq_count(sq_cur(), last) == 1, "same editor records a LAYER 13 chord");
    tap_button(EMU_B_ARP);
    hold_button(EMU_B_EDIT, 1);
    tap_button(EMU_B_ARP);
    hold_button(EMU_B_EDIT, 0);
    CHECK(cu.scr == SCR_ARP && sq_arp_edit, "EDIT + ARP opens the existing editor on LAYER 13");
    turn_knob(EMU_E_K2, 1);
    turn_knob(EMU_E_K4, 1);
    CHECK(cs.layer_arp_own == (1u << (CF_NLAYERS - 1u)) &&
          cs_layer_arp(&cs, CF_NLAYERS - 1u)->mode == CF_ARP_DOWN && cs.arp.mode == CF_ARP_UP,
          "the last layer keeps its own arpeggiator parameters");
    tap_button(EMU_B_ARP);
    tap_button(EMU_B_SAVE);
    sq_pat_t *p = sq_cur();
    p->follow = 0;
    for (uint32_t t = 0; t < SQ_NTRK; t++) {
        p->tb[t] = 1;
        if (t != SQ_DRUMS)
            sq_put(p, &(sq_ev_t){.trk = t, .n = 3, .note = {60, 64, 67}, .len = SQ_U, .rootkey = 0xff});
    }
    p->hit[0][0] = 1;
    p->arp |= 1u << SQ_LAYER1;
    tap_button(EMU_B_PLAY);
    web_step(500);
    CHECK(cfa_sq[1].n && cfa_sq[CF_NLAYERS].n && cfa_sq[1].idx < cfa_sq[CF_NLAYERS].idx &&
          cfa_sq[CF_NLAYERS].part == part, "both arpeggiators advance at their own rate on their assigned parts");
    turn_knob(EMU_E_K4, 1);
    CHECK(p->mute == (1u << last) && !cfa_sq[CF_NLAYERS].n && cfa_sq[1].n, "high-bit mute stops only LAYER 13");
    tap_button(EMU_B_PLAY);
    web_step(8000);
    sq_load();
    cfps_load();
    CHECK(p->mute == (1u << last) && p->arp == ((1u << last) | (1u << SQ_LAYER1)) &&
          cfps.r[0][part].own && sq_count(p, last) == 1, "extended flash keeps the last layer's pattern state");
    CHECK(cf_settings_load() && *cs_level(part) == 98 &&
          cs_layer_arp(&cs, CF_NLAYERS - 1u)->mode == CF_ARP_DOWN, "the larger settings log restores the last layer");
    CHECK(trk_nvoice(&trk[CF_PART_LAYER1]) == 16u && trk_nvoice(&trk[part]) == 16u,
          "both ends of the layer range have 16 voice slots");
}
#endif

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "one gesture scenario is required (see check.yml)\n");
        return 2;
    }
    int migration = !strncmp(argv[1], "migration", 9);
    if (migration) {
        unsigned mute = str_eq(argv[1], "migration-mutes") ? 0u :
                        str_eq(argv[1], "migration-muted") ? 3u : SQ_MUTE_OWN;
        seed_migration(mute, str_eq(argv[1], "migration-v8") ? SQ_NPAT : SQ_OLD_NPAT,
                       str_eq(argv[1], "migration-v5") ? SQ_PAT5 : SQ_PAT6);
    }
    web_boot();
    web_step(1900);
    if (migration) check_migration();
    else if (str_eq(argv[1], "ten-patterns")) check_ten_patterns();
    else if (str_eq(argv[1], "five-tracks")) check_five_tracks();
#ifdef CF_WEB_16
    else if (str_eq(argv[1], "sixteen-tracks")) check_sixteen_tracks();
#endif
    else if (str_eq(argv[1], "copy-other")) check_rhythm_copy(0, -1);
    else if (str_eq(argv[1], "copy-same")) check_rhythm_copy(1, -1);
    else if (str_eq(argv[1], "copy-empty")) check_rhythm_copy(2, -1);
    else if (str_eq(argv[1], "copy-cancel-play")) check_rhythm_copy(0, EMU_B_PLAY);
    else if (str_eq(argv[1], "copy-cancel-rec")) check_rhythm_copy(0, EMU_B_REC);
    else if (str_eq(argv[1], "sel-bars")) check_clear_cue(CHANGE_BARS);
    else if (str_eq(argv[1], "sel-position")) check_clear_cue(CHANGE_POSITION);
    else if (str_eq(argv[1], "sel-drum")) check_clear_cue(CHANGE_DRUM);
    else {
        fprintf(stderr, "unknown gesture scenario: %s\n", argv[1]);
        return 2;
    }
    printf("%s: %u checks, %u failed\n", argv[1], test_checks, test_failed);
    return test_failed ? 1 : 0;
}
