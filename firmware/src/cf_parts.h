/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef CF_PARTS_H
#define CF_PARTS_H
#include <stdint.h>

/* Synth parts are contiguous. The sequencer keeps its own persistent track IDs. */
enum { CF_PART_CHORD, CF_PART_BASS, CF_PART_LAYER1, CF_PART_LAYER2,
#ifdef CF_WEB_16
       CF_SYNTH_PARTS = CF_PART_LAYER1 + 13,
#else
       CF_SYNTH_PARTS,
#endif
       CF_PART_DRUMS = CF_SYNTH_PARTS };
#define CF_NLAYERS (CF_SYNTH_PARTS - CF_PART_LAYER1)
#ifdef CF_WEB_16
#define CF_EXT_SEQ_CHUNKS 24u
#define CF_EXT_LAYERS (CF_NLAYERS - 2u)
#define CF_WEB_FLASH_SIZE 0x200000u
typedef uint16_t cf_part_mask_t;
#else
typedef uint8_t cf_part_mask_t;
#endif
#define CF_NPART (CF_SYNTH_PARTS + 1u)
/* Reserve only the voice slots the CoralFlower allocator can use. Keep the
 * 16-key mono stack separate so priority and fallback behave as before. */
#define NVOICE (CF_CHORD_POLY > CF_PART_POLY ? CF_CHORD_POLY : CF_PART_POLY)
#define CF_PART_IS_LAYER(part) ((uint32_t)(part) - CF_PART_LAYER1 < CF_NLAYERS)

#endif
