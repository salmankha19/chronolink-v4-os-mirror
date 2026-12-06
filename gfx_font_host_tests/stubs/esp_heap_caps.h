#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name.
 *
 * The three functions are DECLARED here and defined in test_gfx.cpp, not
 * inlined, because the fill-scratch checks need three things the driver's own
 * heap gives the platform and a transparent malloc cannot:
 *
 *   - a registry of live blocks, so the driver's single DMA scratch can be
 *     found and measured from the test side;
 *   - poison on allocation, so a word the driver never wrote reads back as
 *     0xA5A5 instead of whatever free() left there -- which is what makes
 *     "the fill loop skipped this entry" a deterministic FAIL;
 *   - a one-shot allocation failure, so ensure_fill_dma_buf()'s
 *     free-and-replace path can be reached at all (a fill always asks for the
 *     whole chunk, so the scratch can only be replaced after an allocation
 *     that failed, never by asking for more than it already holds).
 *
 * On the host every block is "DMA capable", which is the branch the firmware
 * takes for the scratch buffer. */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define MALLOC_CAP_DMA      (1U << 3)
#define MALLOC_CAP_8BIT     (1U << 2)
#define MALLOC_CAP_INTERNAL (1U << 11)
#define MALLOC_CAP_SPIRAM   (1U << 10)

#ifdef __cplusplus
extern "C" {
#endif

void *heap_caps_malloc(size_t size, uint32_t caps);
void  heap_caps_free(void *ptr);
bool  esp_ptr_dma_capable(const void *p);

#ifdef __cplusplus
}
#endif

