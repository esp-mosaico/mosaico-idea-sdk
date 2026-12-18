/* QR Code generator library (C), as bundled in LVGL 9.5
 * (src/libs/qrcode/qrcodegen.c): the byte-mode encoder lv_qrcode uses, with
 * LVGL's two additions. Only the names and the indentation changed: the
 * helpers are static and the four functions mosaico_qr.c calls carry the
 * mosaico_qrgen_ prefix, so that the module links next to LVGL's own copy.
 *
 * Copyright (c) Project Nayuki. (MIT License)
 * https://www.nayuki.io/page/qr-code-generator-library
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 * - The above copyright notice and this permission notice shall be included in
 *   all copies or substantial portions of the Software.
 * - The Software is provided "as is", without warranty of any kind, express or
 *   implied, including but not limited to the warranties of merchantability,
 *   fitness for a particular purpose and noninfringement. In no event shall the
 *   authors or copyright holders be liable for any claim, damages or other
 *   liability, whether in an action of contract, tort or otherwise, arising from,
 *   out of or in connection with the Software or the use or other dealings in the
 *   Software. */
#include "mosaico_qr_qrcodegen.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum mosaico_qrgen_mode {
  MOSAICO_QRGEN_MODE_NUMERIC = 0x1,
  MOSAICO_QRGEN_MODE_ALPHANUMERIC = 0x2,
  MOSAICO_QRGEN_MODE_BYTE = 0x4,
  MOSAICO_QRGEN_MODE_KANJI = 0x8,
  MOSAICO_QRGEN_MODE_ECI = 0x7,
};

struct mosaico_qrgen_segment {
  enum mosaico_qrgen_mode mode;
  int numChars;
  uint8_t *data;
  int bitLength;
};

static void appendBitsToBuffer(unsigned int val, int numBits, uint8_t buffer[], int *bitLen);
static bool encodeSegmentsAdvanced(const struct mosaico_qrgen_segment segs[], size_t len,
                                   enum mosaico_qrgen_ecc ecl, int minVersion, int maxVersion, int mask,
                                   bool boostEcl, uint8_t tempBuffer[], uint8_t qrcode[]);
static void addEccAndInterleave(uint8_t data[], int version, enum mosaico_qrgen_ecc ecl, uint8_t result[]);
static int getNumDataCodewords(int version, enum mosaico_qrgen_ecc ecl);
static int getNumRawDataModules(int ver);
static void calcReedSolomonGenerator(int degree, uint8_t result[]);
static void calcReedSolomonRemainder(const uint8_t data[], int dataLen, const uint8_t generator[],
                                     int degree, uint8_t result[]);
static uint8_t finiteFieldMultiply(uint8_t x, uint8_t y);
static void initializeFunctionModules(int version, uint8_t qrcode[]);
static void drawWhiteFunctionModules(uint8_t qrcode[], int version);
static void drawFormatBits(enum mosaico_qrgen_ecc ecl, int mask, uint8_t qrcode[]);
static int getAlignmentPatternPositions(int version, uint8_t result[7]);
static void fillRectangle(int left, int top, int width, int height, uint8_t qrcode[]);
static void drawCodewords(const uint8_t data[], int dataLen, uint8_t qrcode[]);
static void applyMask(const uint8_t functionModules[], uint8_t qrcode[], int mask);
static long getPenaltyScore(const uint8_t qrcode[]);
static void addRunToHistory(unsigned char run, unsigned char history[7]);
static bool hasFinderLikePattern(const unsigned char runHistory[7]);
static int getSize(const uint8_t qrcode[]);
static bool getModule(const uint8_t qrcode[], int x, int y);
static void setModule(uint8_t qrcode[], int x, int y, bool isBlack);
static void setModuleBounded(uint8_t qrcode[], int x, int y, bool isBlack);
static bool getBit(int x, int i);
static int calcSegmentBitLength(enum mosaico_qrgen_mode mode, size_t numChars);
static int getTotalBits(const struct mosaico_qrgen_segment segs[], size_t len, int version);
static int numCharCountBits(enum mosaico_qrgen_mode mode, int version);

/* ---- tables ------------------------------------------------------------------ */

/* For generating error correction codes; index 0 is padding. */
static const int8_t ECC_CODEWORDS_PER_BLOCK[4][41] = {
    {-1,  7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30}, /* Low */
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28}, /* Medium */
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30}, /* Quartile */
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30}, /* High */
};

#define REED_SOLOMON_DEGREE_MAX 30 /* from the table above */

static const int8_t NUM_ERROR_CORRECTION_BLOCKS[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4,  4,  4,  4,  4,  6,  6,  6,  6,  7,  8,  8,  9,  9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25}, /* Low */
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5,  5,  8,  9,  9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49}, /* Medium */
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8,  8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68}, /* Quartile */
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81}, /* High */
};

/* For the automatic mask choice. */
static const int PENALTY_N1 = 3;
static const int PENALTY_N2 = 3;
static const int PENALTY_N3 = 40;
static const int PENALTY_N4 = 10;

/* ---- encoding ------------------------------------------------------------------- */

bool mosaico_qrgen_encode_binary(uint8_t dataAndTemp[], size_t dataLen, uint8_t qrcode[],
                                 enum mosaico_qrgen_ecc ecl, int minVersion, int maxVersion, int mask,
                                 bool boostEcl) {
  struct mosaico_qrgen_segment seg;
  seg.mode = MOSAICO_QRGEN_MODE_BYTE;
  seg.bitLength = calcSegmentBitLength(seg.mode, dataLen);
  if (seg.bitLength == -1) {
    qrcode[0] = 0; /* an invalid size, for safety */
    return false;
  }
  seg.numChars = (int)dataLen;
  seg.data = dataAndTemp;
  return encodeSegmentsAdvanced(&seg, 1, ecl, minVersion, maxVersion, mask, boostEcl, dataAndTemp, qrcode);
}

/* Appends the numBits low-order bits of val to the bit buffer. */
static void appendBitsToBuffer(unsigned int val, int numBits, uint8_t buffer[], int *bitLen) {
  for (int i = numBits - 1; i >= 0; i--, (*bitLen)++)
    buffer[*bitLen >> 3] |= ((val >> i) & 1) << (7 - (*bitLen & 7));
}

static bool encodeSegmentsAdvanced(const struct mosaico_qrgen_segment segs[], size_t len,
                                   enum mosaico_qrgen_ecc ecl, int minVersion, int maxVersion, int mask,
                                   bool boostEcl, uint8_t tempBuffer[], uint8_t qrcode[]) {
  /* The smallest version that fits. */
  int version, dataUsedBits;
  for (version = minVersion;; version++) {
    int dataCapacityBits = getNumDataCodewords(version, ecl) * 8;
    dataUsedBits = getTotalBits(segs, len, version);
    if (dataUsedBits != -1 && dataUsedBits <= dataCapacityBits) break;
    if (version >= maxVersion) {
      qrcode[0] = 0;
      return false;
    }
  }

  /* Raise the error correction level while the data still fits. */
  for (int i = (int)MOSAICO_QRGEN_ECC_MEDIUM; i <= (int)MOSAICO_QRGEN_ECC_HIGH; i++) {
    if (boostEcl && dataUsedBits <= getNumDataCodewords(version, (enum mosaico_qrgen_ecc)i) * 8)
      ecl = (enum mosaico_qrgen_ecc)i;
  }

  /* The data bit string. */
  memset(qrcode, 0, MOSAICO_QRGEN_BUFFER_LEN_FOR_VERSION(version) * sizeof(qrcode[0]));
  int bitLen = 0;
  for (size_t i = 0; i < len; i++) {
    const struct mosaico_qrgen_segment *seg = &segs[i];
    appendBitsToBuffer((unsigned int)seg->mode, 4, qrcode, &bitLen);
    appendBitsToBuffer((unsigned int)seg->numChars, numCharCountBits(seg->mode, version), qrcode, &bitLen);
    for (int j = 0; j < seg->bitLength; j++)
      appendBitsToBuffer((seg->data[j >> 3] >> (7 - (j & 7))) & 1, 1, qrcode, &bitLen);
  }

  /* The terminator, padded up to a byte. */
  int dataCapacityBits = getNumDataCodewords(version, ecl) * 8;
  int terminatorBits = dataCapacityBits - bitLen;
  if (terminatorBits > 4) terminatorBits = 4;
  appendBitsToBuffer(0, terminatorBits, qrcode, &bitLen);
  appendBitsToBuffer(0, (8 - bitLen % 8) % 8, qrcode, &bitLen);

  /* Alternating pad bytes up to the capacity. */
  for (uint8_t padByte = 0xEC; bitLen < dataCapacityBits; padByte ^= 0xEC ^ 0x11)
    appendBitsToBuffer(padByte, 8, qrcode, &bitLen);

  /* The function and data codeword modules. */
  addEccAndInterleave(qrcode, version, ecl, tempBuffer);
  initializeFunctionModules(version, qrcode);
  drawCodewords(tempBuffer, getNumRawDataModules(version) / 8, qrcode);
  drawWhiteFunctionModules(qrcode, version);
  initializeFunctionModules(version, tempBuffer);

  /* The mask. */
  if (mask == MOSAICO_QRGEN_MASK_AUTO) {
    long minPenalty = LONG_MAX;
    for (int i = 0; i < 8; i++) {
      applyMask(tempBuffer, qrcode, i);
      drawFormatBits(ecl, i, qrcode);
      long penalty = getPenaltyScore(qrcode);
      if (penalty < minPenalty) {
        mask = i;
        minPenalty = penalty;
      }
      applyMask(tempBuffer, qrcode, i); /* undone by the XOR */
    }
  }
  applyMask(tempBuffer, qrcode, mask);
  drawFormatBits(ecl, mask, qrcode);
  return true;
}

/* ---- error correction ------------------------------------------------------------ */

static void addEccAndInterleave(uint8_t data[], int version, enum mosaico_qrgen_ecc ecl, uint8_t result[]) {
  int numBlocks = NUM_ERROR_CORRECTION_BLOCKS[(int)ecl][version];
  int blockEccLen = ECC_CODEWORDS_PER_BLOCK[(int)ecl][version];
  int rawCodewords = getNumRawDataModules(version) / 8;
  int dataLen = getNumDataCodewords(version, ecl);
  int numShortBlocks = numBlocks - rawCodewords % numBlocks;
  int shortBlockDataLen = rawCodewords / numBlocks - blockEccLen;

  /* Split into blocks, calculate the ECC, and interleave the bytes. */
  uint8_t generator[REED_SOLOMON_DEGREE_MAX];
  calcReedSolomonGenerator(blockEccLen, generator);
  const uint8_t *dat = data;
  for (int i = 0; i < numBlocks; i++) {
    int datLen = shortBlockDataLen + (i < numShortBlocks ? 0 : 1);
    uint8_t *ecc = &data[dataLen]; /* temporary storage */
    calcReedSolomonRemainder(dat, datLen, generator, blockEccLen, ecc);
    for (int j = 0, k = i; j < datLen; j++, k += numBlocks) { /* the data */
      if (j == shortBlockDataLen) k -= numShortBlocks;
      result[k] = dat[j];
    }
    for (int j = 0, k = dataLen + i; j < blockEccLen; j++, k += numBlocks) /* the ECC */
      result[k] = ecc[j];
    dat += datLen;
  }
}

static int getNumDataCodewords(int version, enum mosaico_qrgen_ecc ecl) {
  int v = version, e = (int)ecl;
  return getNumRawDataModules(v) / 8 - ECC_CODEWORDS_PER_BLOCK[e][v] * NUM_ERROR_CORRECTION_BLOCKS[e][v];
}

static int getNumRawDataModules(int ver) {
  int result = (16 * ver + 128) * ver + 64;
  if (ver >= 2) {
    int numAlign = ver / 7 + 2;
    result -= (25 * numAlign - 10) * numAlign - 55;
    if (ver >= 7) result -= 36;
  }
  return result;
}

static void calcReedSolomonGenerator(int degree, uint8_t result[]) {
  /* Start with the monomial x^0. */
  memset(result, 0, (size_t)degree * sizeof(result[0]));
  result[degree - 1] = 1;

  /* (x - r^0) * (x - r^1) * ... * (x - r^{degree-1}) without the highest
   * term, r = 0x02 in GF(2^8/0x11D). */
  uint8_t root = 1;
  for (int i = 0; i < degree; i++) {
    for (int j = 0; j < degree; j++) {
      result[j] = finiteFieldMultiply(result[j], root);
      if (j + 1 < degree) result[j] ^= result[j + 1];
    }
    root = finiteFieldMultiply(root, 0x02);
  }
}

static void calcReedSolomonRemainder(const uint8_t data[], int dataLen, const uint8_t generator[],
                                     int degree, uint8_t result[]) {
  memset(result, 0, (size_t)degree * sizeof(result[0]));
  for (int i = 0; i < dataLen; i++) {
    uint8_t factor = data[i] ^ result[0];
    memmove(&result[0], &result[1], (size_t)(degree - 1) * sizeof(result[0]));
    result[degree - 1] = 0;
    for (int j = 0; j < degree; j++) result[j] ^= finiteFieldMultiply(generator[j], factor);
  }
}

static uint8_t finiteFieldMultiply(uint8_t x, uint8_t y) {
  /* Russian peasant multiplication. */
  uint8_t z = 0;
  for (int i = 7; i >= 0; i--) {
    z = (uint8_t)((z << 1) ^ ((z >> 7) * 0x11D));
    z ^= ((y >> i) & 1) * x;
  }
  return z;
}

/* ---- function modules -------------------------------------------------------------- */

static void initializeFunctionModules(int version, uint8_t qrcode[]) {
  int qrsize = version * 4 + 17;
  memset(qrcode, 0, (size_t)((qrsize * qrsize + 7) / 8 + 1) * sizeof(qrcode[0]));
  qrcode[0] = (uint8_t)qrsize;

  /* The timing patterns. */
  fillRectangle(6, 0, 1, qrsize, qrcode);
  fillRectangle(0, 6, qrsize, 1, qrcode);

  /* Three finder patterns and the format bits. */
  fillRectangle(0, 0, 9, 9, qrcode);
  fillRectangle(qrsize - 8, 0, 8, 9, qrcode);
  fillRectangle(0, qrsize - 8, 9, 8, qrcode);

  /* The alignment patterns. */
  uint8_t alignPatPos[7];
  int numAlign = getAlignmentPatternPositions(version, alignPatPos);
  for (int i = 0; i < numAlign; i++) {
    for (int j = 0; j < numAlign; j++) {
      if (!((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0)))
        fillRectangle(alignPatPos[i] - 2, alignPatPos[j] - 2, 5, 5, qrcode);
    }
  }

  /* The version blocks. */
  if (version >= 7) {
    fillRectangle(qrsize - 11, 0, 3, 6, qrcode);
    fillRectangle(0, qrsize - 11, 6, 3, qrcode);
  }
}

static void drawWhiteFunctionModules(uint8_t qrcode[], int version) {
  /* The timing patterns. */
  int qrsize = getSize(qrcode);
  for (int i = 7; i < qrsize - 7; i += 2) {
    setModule(qrcode, 6, i, false);
    setModule(qrcode, i, 6, false);
  }

  /* Three finder patterns. */
  for (int dy = -4; dy <= 4; dy++) {
    for (int dx = -4; dx <= 4; dx++) {
      int dist = abs(dx);
      if (abs(dy) > dist) dist = abs(dy);
      if (dist == 2 || dist == 4) {
        setModuleBounded(qrcode, 3 + dx, 3 + dy, false);
        setModuleBounded(qrcode, qrsize - 4 + dx, 3 + dy, false);
        setModuleBounded(qrcode, 3 + dx, qrsize - 4 + dy, false);
      }
    }
  }

  /* The alignment patterns. */
  uint8_t alignPatPos[7];
  int numAlign = getAlignmentPatternPositions(version, alignPatPos);
  for (int i = 0; i < numAlign; i++) {
    for (int j = 0; j < numAlign; j++) {
      if ((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0))
        continue;
      for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++)
          setModule(qrcode, alignPatPos[i] + dx, alignPatPos[j] + dy, dx == 0 && dy == 0);
      }
    }
  }

  /* The version blocks. */
  if (version >= 7) {
    int rem = version;
    for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    long bits = (long)version << 12 | rem;

    for (int i = 0; i < 6; i++) {
      for (int j = 0; j < 3; j++) {
        int k = qrsize - 11 + j;
        setModule(qrcode, k, i, (bits & 1) != 0);
        setModule(qrcode, i, k, (bits & 1) != 0);
        bits >>= 1;
      }
    }
  }
}

static void drawFormatBits(enum mosaico_qrgen_ecc ecl, int mask, uint8_t qrcode[]) {
  static const int table[] = {1, 0, 3, 2};
  int data = table[(int)ecl] << 3 | mask;
  int rem = data;
  for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
  int bits = (data << 10 | rem) ^ 0x5412;

  /* The first copy. */
  for (int i = 0; i <= 5; i++) setModule(qrcode, 8, i, getBit(bits, i));
  setModule(qrcode, 8, 7, getBit(bits, 6));
  setModule(qrcode, 8, 8, getBit(bits, 7));
  setModule(qrcode, 7, 8, getBit(bits, 8));
  for (int i = 9; i < 15; i++) setModule(qrcode, 14 - i, 8, getBit(bits, i));

  /* The second copy. */
  int qrsize = getSize(qrcode);
  for (int i = 0; i < 8; i++) setModule(qrcode, qrsize - 1 - i, 8, getBit(bits, i));
  for (int i = 8; i < 15; i++) setModule(qrcode, 8, qrsize - 15 + i, getBit(bits, i));
  setModule(qrcode, 8, qrsize - 8, true); /* always black */
}

static int getAlignmentPatternPositions(int version, uint8_t result[7]) {
  if (version == 1) return 0;
  int numAlign = version / 7 + 2;
  int step = (version == 32) ? 26 : (version * 4 + numAlign * 2 + 1) / (numAlign * 2 - 2) * 2;
  for (int i = numAlign - 1, pos = version * 4 + 10; i >= 1; i--, pos -= step) result[i] = (uint8_t)pos;
  result[0] = 6;
  return numAlign;
}

static void fillRectangle(int left, int top, int width, int height, uint8_t qrcode[]) {
  for (int dy = 0; dy < height; dy++) {
    for (int dx = 0; dx < width; dx++) setModule(qrcode, left + dx, top + dy, true);
  }
}

/* ---- data modules and masking --------------------------------------------------------- */

static void drawCodewords(const uint8_t data[], int dataLen, uint8_t qrcode[]) {
  int qrsize = getSize(qrcode);
  int i = 0; /* the bit index into the data */
  /* The zigzag scan. */
  for (int right = qrsize - 1; right >= 1; right -= 2) {
    if (right == 6) right = 5;
    for (int vert = 0; vert < qrsize; vert++) {
      for (int j = 0; j < 2; j++) {
        int x = right - j;
        bool upward = ((right + 1) & 2) == 0;
        int y = upward ? qrsize - 1 - vert : vert;
        if (!getModule(qrcode, x, y) && i < dataLen * 8) {
          bool black = getBit(data[i >> 3], 7 - (i & 7));
          setModule(qrcode, x, y, black);
          i++;
        }
      }
    }
  }
}

static void applyMask(const uint8_t functionModules[], uint8_t qrcode[], int mask) {
  int qrsize = getSize(qrcode);
  for (int y = 0; y < qrsize; y++) {
    for (int x = 0; x < qrsize; x++) {
      if (getModule(functionModules, x, y)) continue;
      bool invert;
      switch (mask) {
        case 0: invert = (x + y) % 2 == 0; break;
        case 1: invert = y % 2 == 0; break;
        case 2: invert = x % 3 == 0; break;
        case 3: invert = (x + y) % 3 == 0; break;
        case 4: invert = (x / 3 + y / 2) % 2 == 0; break;
        case 5: invert = x * y % 2 + x * y % 3 == 0; break;
        case 6: invert = (x * y % 2 + x * y % 3) % 2 == 0; break;
        case 7: invert = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
        default: return;
      }
      bool val = getModule(qrcode, x, y);
      setModule(qrcode, x, y, val ^ invert);
    }
  }
}

static long getPenaltyScore(const uint8_t qrcode[]) {
  int qrsize = getSize(qrcode);
  long result = 0;

  /* Runs of one colour in a row, and finder-like patterns. */
  for (int y = 0; y < qrsize; y++) {
    unsigned char runHistory[7] = {0};
    bool color = false;
    unsigned char runX = 0;
    for (int x = 0; x < qrsize; x++) {
      if (getModule(qrcode, x, y) == color) {
        runX++;
        if (runX == 5) result += PENALTY_N1;
        else if (runX > 5) result++;
      } else {
        addRunToHistory(runX, runHistory);
        if (!color && hasFinderLikePattern(runHistory)) result += PENALTY_N3;
        color = getModule(qrcode, x, y);
        runX = 1;
      }
    }
    addRunToHistory(runX, runHistory);
    if (color) addRunToHistory(0, runHistory); /* a dummy white run */
    if (hasFinderLikePattern(runHistory)) result += PENALTY_N3;
  }
  /* The same in the columns. */
  for (int x = 0; x < qrsize; x++) {
    unsigned char runHistory[7] = {0};
    bool color = false;
    unsigned char runY = 0;
    for (int y = 0; y < qrsize; y++) {
      if (getModule(qrcode, x, y) == color) {
        runY++;
        if (runY == 5) result += PENALTY_N1;
        else if (runY > 5) result++;
      } else {
        addRunToHistory(runY, runHistory);
        if (!color && hasFinderLikePattern(runHistory)) result += PENALTY_N3;
        color = getModule(qrcode, x, y);
        runY = 1;
      }
    }
    addRunToHistory(runY, runHistory);
    if (color) addRunToHistory(0, runHistory); /* a dummy white run */
    if (hasFinderLikePattern(runHistory)) result += PENALTY_N3;
  }

  /* 2x2 blocks of one colour. */
  for (int y = 0; y < qrsize - 1; y++) {
    for (int x = 0; x < qrsize - 1; x++) {
      bool color = getModule(qrcode, x, y);
      if (color == getModule(qrcode, x + 1, y) && color == getModule(qrcode, x, y + 1) &&
          color == getModule(qrcode, x + 1, y + 1))
        result += PENALTY_N2;
    }
  }

  /* The balance of black and white. */
  int black = 0;
  for (int y = 0; y < qrsize; y++) {
    for (int x = 0; x < qrsize; x++) {
      if (getModule(qrcode, x, y)) black++;
    }
  }
  int total = qrsize * qrsize;
  /* The smallest k >= 0 with (45-5k)% <= black/total <= (55+5k)%. */
  int k = (int)((labs(black * 20L - total * 10L) + total - 1) / total) - 1;
  result += k * PENALTY_N4;
  return result;
}

static void addRunToHistory(unsigned char run, unsigned char history[7]) {
  memmove(&history[1], &history[0], 6 * sizeof(history[0]));
  history[0] = run;
}

static bool hasFinderLikePattern(const unsigned char runHistory[7]) {
  unsigned char n = runHistory[1];
  return n > 0 && runHistory[2] == n && runHistory[4] == n && runHistory[5] == n &&
         runHistory[3] == n * 3 && (runHistory[0] >= n * 4 || runHistory[6] >= n * 4);
}

/* ---- modules ------------------------------------------------------------------------------ */

static int getSize(const uint8_t qrcode[]) {
  return qrcode[0];
}

bool mosaico_qrgen_get_module(const uint8_t qrcode[], int x, int y) {
  int qrsize = qrcode[0];
  return (0 <= x && x < qrsize && 0 <= y && y < qrsize) && getModule(qrcode, x, y);
}

static bool getModule(const uint8_t qrcode[], int x, int y) {
  int qrsize = qrcode[0];
  int index = y * qrsize + x;
  return getBit(qrcode[(index >> 3) + 1], index & 7);
}

static void setModule(uint8_t qrcode[], int x, int y, bool isBlack) {
  int qrsize = qrcode[0];
  int index = y * qrsize + x;
  int bitIndex = index & 7;
  int byteIndex = (index >> 3) + 1;
  if (isBlack) qrcode[byteIndex] |= (uint8_t)(1 << bitIndex);
  else qrcode[byteIndex] &= (uint8_t)((1 << bitIndex) ^ 0xFF);
}

static void setModuleBounded(uint8_t qrcode[], int x, int y, bool isBlack) {
  int qrsize = qrcode[0];
  if (0 <= x && x < qrsize && 0 <= y && y < qrsize) setModule(qrcode, x, y, isBlack);
}

static bool getBit(int x, int i) {
  return ((x >> i) & 1) != 0;
}

/* ---- segments ------------------------------------------------------------------------------- */

static int calcSegmentBitLength(enum mosaico_qrgen_mode mode, size_t numChars) {
  if (numChars > (unsigned int)INT16_MAX) return -1;
  long result = (long)numChars;
  if (mode == MOSAICO_QRGEN_MODE_NUMERIC) result = (result * 10 + 2) / 3;
  else if (mode == MOSAICO_QRGEN_MODE_ALPHANUMERIC) result = (result * 11 + 1) / 2;
  else if (mode == MOSAICO_QRGEN_MODE_BYTE) result *= 8;
  else if (mode == MOSAICO_QRGEN_MODE_KANJI) result *= 13;
  else if (mode == MOSAICO_QRGEN_MODE_ECI && numChars == 0) result = 3 * 8;
  else return -1;
  if ((unsigned int)result > (unsigned int)INT16_MAX) return -1;
  return (int)result;
}

static int getTotalBits(const struct mosaico_qrgen_segment segs[], size_t len, int version) {
  long result = 0;
  for (size_t i = 0; i < len; i++) {
    int numChars = segs[i].numChars;
    int bitLength = segs[i].bitLength;
    int ccbits = numCharCountBits(segs[i].mode, version);
    if (numChars >= (1L << ccbits)) return -1; /* the count does not fit its field */
    result += 4L + ccbits + bitLength;
    if (result > INT16_MAX) return -1;
  }
  return (int)result;
}

static int numCharCountBits(enum mosaico_qrgen_mode mode, int version) {
  int i = (version + 7) / 17;
  switch (mode) {
    case MOSAICO_QRGEN_MODE_NUMERIC: {
      static const int temp[] = {10, 12, 14};
      return temp[i];
    }
    case MOSAICO_QRGEN_MODE_ALPHANUMERIC: {
      static const int temp[] = {9, 11, 13};
      return temp[i];
    }
    case MOSAICO_QRGEN_MODE_BYTE: {
      static const int temp[] = {8, 16, 16};
      return temp[i];
    }
    case MOSAICO_QRGEN_MODE_KANJI: {
      static const int temp[] = {8, 10, 12};
      return temp[i];
    }
    case MOSAICO_QRGEN_MODE_ECI:
      return 0;
    default:
      return -1;
  }
}

/* ---- LVGL's additions ------------------------------------------------------------------------- */

int mosaico_qrgen_min_fit_version(enum mosaico_qrgen_ecc ecl, size_t dataLen) {
  struct mosaico_qrgen_segment seg;
  seg.mode = MOSAICO_QRGEN_MODE_BYTE;
  seg.bitLength = calcSegmentBitLength(seg.mode, dataLen);
  seg.numChars = (int)dataLen;

  for (int version = MOSAICO_QRGEN_VERSION_MIN; version <= MOSAICO_QRGEN_VERSION_MAX; version++) {
    int dataCapacityBits = getNumDataCodewords(version, ecl) * 8;
    int dataUsedBits = getTotalBits(&seg, 1, version);
    if (dataUsedBits != -1 && dataUsedBits <= dataCapacityBits) return version;
  }
  return -1;
}

int mosaico_qrgen_version2size(int version) {
  if (version < MOSAICO_QRGEN_VERSION_MIN || version > MOSAICO_QRGEN_VERSION_MAX) return -1;
  return ((version - 1) * 4 + 21);
}
