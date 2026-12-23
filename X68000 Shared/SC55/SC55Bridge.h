#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
// Single instance. All calls must use the same serial worker queue.
bool X68SC55_Load(const uint8_t *program1, size_t size1,
                 const uint8_t *program2, size_t size2,
                 const uint8_t *wave1, const uint8_t *wave2,
                 const uint8_t *wave3, size_t waveSize);
void X68SC55_Reset(void);
bool X68SC55_Send(const uint8_t *bytes, size_t count);
bool X68SC55_Render(float *left, float *right, size_t frames);
// Experimental mk1 engine. Same worker and 64 kHz output as above.
bool X68Native_Load(const uint8_t *cpu, size_t cpuSize, const uint8_t *control, size_t size, const uint8_t *a,
                    const uint8_t *b, const uint8_t *c, size_t bytes);
void X68Native_Unload(void);
void X68Native_Reset(void);
bool X68Native_Send(const uint8_t *bytes, size_t count);
bool X68Native_Render(float *left, float *right, size_t frames);
#ifdef __cplusplus
}
#endif
