#include <stdint.h>
#include <stdio.h>
#include <x68k/dos.h>
#include <x68k/iocs.h>

/*
 * IOCS _TXRASCPY and CRTC raster-copy timing test.
 *
 * The IOCS tests verify copy data and plane selection.  The direct CRTC
 * test distinguishes the fixed implementation from the old implementation:
 * while operation bit 3 remains set, one copy must run at every horizontal
 * front porch using the current R21/R22 values.
 *
 * Four normally off-screen text-VRAM raster blocks are saved before the
 * tests and restored before the program exits.
 */

#define TVRAM_BASE       0x00E00000UL
#define TVRAM_PLANE_SIZE 0x00020000UL
#define RASTER_BLOCK_SIZE 512
#define PLANE_COUNT       4

#define CRTC_R21_ADDR     0x00E8002AUL
#define CRTC_R22_ADDR     0x00E8002CUL
#define CRTC_OPERATION    0x00E80481UL
#define CRTC_COPY_BIT     0x08

#define SRC_A_BLOCK       0xF0
#define SRC_B_BLOCK       0xF1
#define DST_A_BLOCK       0xF2
#define DST_B_BLOCK       0xF3
#define SAVED_BLOCKS      4

static const uint8_t test_blocks[SAVED_BLOCKS] = {
  SRC_A_BLOCK,
  SRC_B_BLOCK,
  DST_A_BLOCK,
  DST_B_BLOCK
};

static uint8_t saved_tvram[PLANE_COUNT][SAVED_BLOCKS][RASTER_BLOCK_SIZE];

static volatile uint8_t *tvram_block(int plane, uint8_t block)
{
  return (volatile uint8_t *)(TVRAM_BASE
    + (unsigned long)plane * TVRAM_PLANE_SIZE
    + (unsigned long)block * RASTER_BLOCK_SIZE);
}

static uint8_t pattern_byte(uint8_t seed, int offset)
{
  return (uint8_t)(seed
    ^ (uint8_t)(offset * 13)
    ^ (uint8_t)(offset >> 3));
}

static void fill_pattern(int plane, uint8_t block, uint8_t seed)
{
  volatile uint8_t *p;
  int i;

  p = tvram_block(plane, block);

  for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
    p[i] = pattern_byte((uint8_t)(seed + plane * 0x31), i);
  }
}

static void fill_constant(int plane, uint8_t block, uint8_t value)
{
  volatile uint8_t *p;
  int i;

  p = tvram_block(plane, block);

  for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
    p[i] = value;
  }
}

static int blocks_equal(int plane, uint8_t left, uint8_t right)
{
  volatile const uint8_t *a;
  volatile const uint8_t *b;
  int i;

  a = tvram_block(plane, left);
  b = tvram_block(plane, right);

  for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
    if (a[i] != b[i]) {
      return 0;
    }
  }

  return 1;
}

static int block_is_constant(int plane, uint8_t block, uint8_t value)
{
  volatile const uint8_t *p;
  int i;

  p = tvram_block(plane, block);

  for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
    if (p[i] != value) {
      return 0;
    }
  }

  return 1;
}

static void save_test_blocks(void)
{
  int plane;
  int block_index;
  int i;

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    for (block_index = 0; block_index < SAVED_BLOCKS; ++block_index) {
      volatile const uint8_t *src;

      src = tvram_block(plane, test_blocks[block_index]);

      for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
        saved_tvram[plane][block_index][i] = src[i];
      }
    }
  }
}

static void restore_test_blocks(void)
{
  int plane;
  int block_index;
  int i;

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    for (block_index = 0; block_index < SAVED_BLOCKS; ++block_index) {
      volatile uint8_t *dst;

      dst = tvram_block(plane, test_blocks[block_index]);

      for (i = 0; i < RASTER_BLOCK_SIZE; ++i) {
        dst[i] = saved_tvram[plane][block_index][i];
      }
    }
  }
}

/* Allow many raster boundaries to pass without depending on HSYNC phase. */
static void wait_copy_window(void)
{
  volatile unsigned long i;

  for (i = 0; i < 100000UL; ++i) {
  }
}

static void write_r21(uint16_t value)
{
  *(volatile uint16_t *)CRTC_R21_ADDR = value;
}

static void write_r22(uint8_t source, uint8_t destination)
{
  *(volatile uint16_t *)CRTC_R22_ADDR =
    (uint16_t)(((uint16_t)source << 8) | destination);
}

static void write_operation(uint8_t value)
{
  *(volatile uint8_t *)CRTC_OPERATION = value;
}

static int test_iocs_basic_copy(void)
{
  int plane;

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    fill_pattern(plane, SRC_A_BLOCK, 0x21);
    fill_constant(plane, DST_A_BLOCK, 0xA5);
  }

  _iocs_txrascpy((SRC_A_BLOCK << 8) | DST_A_BLOCK, 1, 0x000F);
  wait_copy_window();
  write_operation(0);

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    if (!blocks_equal(plane, SRC_A_BLOCK, DST_A_BLOCK)) {
      return 0;
    }
  }

  return 1;
}

static int test_iocs_plane_mask(void)
{
  int plane;

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    fill_pattern(plane, SRC_A_BLOCK, 0x42);
    fill_constant(plane, DST_A_BLOCK, 0x5A);
  }

  _iocs_txrascpy((SRC_A_BLOCK << 8) | DST_A_BLOCK, 1, 0x0005);
  wait_copy_window();
  write_operation(0);

  for (plane = 0; plane < PLANE_COUNT; ++plane) {
    if (plane == 0 || plane == 2) {
      if (!blocks_equal(plane, SRC_A_BLOCK, DST_A_BLOCK)) {
        return 0;
      }
    } else if (!block_is_constant(plane, DST_A_BLOCK, 0x5A)) {
      return 0;
    }
  }

  return 1;
}

/*
 * Keep operation bit 3 set for two horizontal front porches.  Changing one
 * source byte between them must be reflected by the second copy.  An
 * implementation that runs only on register writes leaves the old byte in
 * the destination.
 */
static int test_copy_runs_each_front_porch(void)
{
  volatile uint8_t *source;
  volatile uint8_t *destination;
  uint8_t first_value;
  uint8_t second_value;

  fill_pattern(0, SRC_A_BLOCK, 0x66);
  fill_constant(0, DST_A_BLOCK, 0x99);

  source = tvram_block(0, SRC_A_BLOCK);
  destination = tvram_block(0, DST_A_BLOCK);
  first_value = source[0];
  second_value = (uint8_t)(first_value ^ 0xFF);

  write_operation(0);

  write_r21(0x0001);
  write_r22(SRC_A_BLOCK, DST_A_BLOCK);
  write_operation(CRTC_COPY_BIT);

  wait_copy_window();

  source[0] = second_value;

  wait_copy_window();
  write_operation(0);

  return destination[0] == second_value;
}

static int test_zero_plane_mask_is_noop(void)
{
  fill_pattern(0, SRC_A_BLOCK, 0x91);
  fill_constant(0, DST_A_BLOCK, 0x4D);

  write_operation(0);

  write_r21(0x0000);
  write_r22(SRC_A_BLOCK, DST_A_BLOCK);
  write_operation(CRTC_COPY_BIT);

  wait_copy_window();
  write_operation(0);

  return block_is_constant(0, DST_A_BLOCK, 0x4D);
}

static void print_result(const char *name, int passed)
{
  printf("[%s] %s\n", passed ? "PASS" : "FAIL", name);
}

int main(void)
{
  int old_ssp;
  uint16_t old_r21;
  int results[4];
  int passed;
  int i;

  printf("IOCS _TXRASCPY / CRTC raster-copy test\n\n");

  old_ssp = _dos_super(0);
  old_r21 = *(volatile const uint16_t *)CRTC_R21_ADDR;

  write_operation(0);
  save_test_blocks();

  results[0] = test_iocs_basic_copy();
  results[1] = test_iocs_plane_mask();
  results[2] = test_copy_runs_each_front_porch();
  results[3] = test_zero_plane_mask_is_noop();

  write_operation(0);
  write_r21(old_r21);
  restore_test_blocks();
  (void)_dos_super(old_ssp);

  print_result("IOCS basic four-plane copy", results[0]);
  print_result("IOCS plane mask (planes 0 and 2)", results[1]);
  print_result("copy repeats at each front porch", results[2]);
  print_result("zero plane mask is a no-op", results[3]);

  passed = 0;

  for (i = 0; i < 4; ++i) {
    passed += results[i] != 0;
  }

  printf("\nSummary: %d / 4 tests passed.\n", passed);

  return passed == 4 ? 0 : 1;
}
