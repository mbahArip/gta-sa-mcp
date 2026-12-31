import { closeSync, openSync, readSync, writeSync } from "node:fs";

type ColorBucket = { r: number; g: number; b: number; count: number };

const PALETTE_SIZE = 256;
const HIST_BITS = 5;
const HIST_SIZE = 1 << (HIST_BITS * 3);
const SAMPLE_PIXELS = 80_000;

function histogramToBuckets(counts: Float64Array, sumR: Float64Array, sumG: Float64Array, sumB: Float64Array): ColorBucket[] {
  const buckets: ColorBucket[] = [];
  for (let key = 0; key < HIST_SIZE; key++) {
    const count = counts[key] ?? 0;
    if (count <= 0) continue;
    buckets.push({
      r: (sumR[key] ?? 0) / count,
      g: (sumG[key] ?? 0) / count,
      b: (sumB[key] ?? 0) / count,
      count,
    });
  }
  return buckets;
}

// Median-cut: split the box with the widest colour range at its weighted median
// until there are 256 boxes, then average each box into one palette entry.
// Returns the used colour count; unused table slots are padded with a real colour
// so nearest-colour mapping never picks an unused black entry.
function medianCut(buckets: ColorBucket[]): { palette: Uint8Array; count: number } {
  const palette = new Uint8Array(PALETTE_SIZE * 3);
  if (buckets.length === 0) return { palette, count: 1 };
  const padFrom = (used: number): void => {
    const last = Math.max(0, used - 1);
    const r = palette[last * 3 + 0] ?? 0;
    const g = palette[last * 3 + 1] ?? 0;
    const b = palette[last * 3 + 2] ?? 0;
    for (let i = used; i < PALETTE_SIZE; i++) {
      palette[i * 3 + 0] = r;
      palette[i * 3 + 1] = g;
      palette[i * 3 + 2] = b;
    }
  };
  if (buckets.length <= PALETTE_SIZE) {
    for (let i = 0; i < buckets.length; i++) {
      const bucket = buckets[i];
      if (!bucket) continue;
      palette[i * 3 + 0] = Math.round(bucket.r);
      palette[i * 3 + 1] = Math.round(bucket.g);
      palette[i * 3 + 2] = Math.round(bucket.b);
    }
    padFrom(buckets.length);
    return { palette, count: buckets.length };
  }

  const boxes: ColorBucket[][] = [buckets];
  while (boxes.length < PALETTE_SIZE) {
    let bestIndex = -1;
    let bestRange = 0;
    for (let i = 0; i < boxes.length; i++) {
      const box = boxes[i];
      if (!box || box.length < 2) continue;
      let minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
      for (const c of box) {
        if (c.r < minR) minR = c.r;
        if (c.r > maxR) maxR = c.r;
        if (c.g < minG) minG = c.g;
        if (c.g > maxG) maxG = c.g;
        if (c.b < minB) minB = c.b;
        if (c.b > maxB) maxB = c.b;
      }
      const range = Math.max(maxR - minR, maxG - minG, maxB - minB);
      if (range > bestRange) {
        bestRange = range;
        bestIndex = i;
      }
    }
    if (bestIndex < 0) break;
    const box = boxes[bestIndex];
    if (!box) break;
    let minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
    for (const c of box) {
      if (c.r < minR) minR = c.r;
      if (c.r > maxR) maxR = c.r;
      if (c.g < minG) minG = c.g;
      if (c.g > maxG) maxG = c.g;
      if (c.b < minB) minB = c.b;
      if (c.b > maxB) maxB = c.b;
    }
    const rangeR = maxR - minR;
    const rangeG = maxG - minG;
    const rangeB = maxB - minB;
    const axis = rangeR >= rangeG && rangeR >= rangeB ? "r" : rangeG >= rangeB ? "g" : "b";
    box.sort((a, b) => axis === "r" ? a.r - b.r : axis === "g" ? a.g - b.g : a.b - b.b);
    let total = 0;
    for (const c of box) total += c.count;
    let running = 0;
    let splitAt = 1;
    for (let i = 0; i < box.length - 1; i++) {
      running += box[i]?.count ?? 0;
      if (running >= total / 2) {
        splitAt = i + 1;
        break;
      }
      splitAt = i + 2;
    }
    splitAt = Math.min(Math.max(1, splitAt), box.length - 1);
    const right = box.splice(splitAt);
    boxes.push(right);
  }

  for (let i = 0; i < boxes.length && i < PALETTE_SIZE; i++) {
    const box = boxes[i];
    if (!box) continue;
    let r = 0, g = 0, b = 0, count = 0;
    for (const c of box) {
      r += c.r * c.count;
      g += c.g * c.count;
      b += c.b * c.count;
      count += c.count;
    }
    if (count <= 0) continue;
    palette[i * 3 + 0] = Math.round(r / count);
    palette[i * 3 + 1] = Math.round(g / count);
    palette[i * 3 + 2] = Math.round(b / count);
  }
  const used = Math.max(1, Math.min(boxes.length, PALETTE_SIZE));
  padFrom(used);
  return { palette, count: used };
}

function buildAdaptivePalette(rawPath: string, width: number, height: number, frameCount: number): { palette: Uint8Array; count: number } {
  const frameBytes = width * height * 3;
  const pixelsPerFrame = width * height;
  const totalPixels = pixelsPerFrame * frameCount;
  const pixelStride = Math.max(1, Math.floor(totalPixels / SAMPLE_PIXELS));
  const counts = new Float64Array(HIST_SIZE);
  const sumR = new Float64Array(HIST_SIZE);
  const sumG = new Float64Array(HIST_SIZE);
  const sumB = new Float64Array(HIST_SIZE);
  const fd = openSync(rawPath, "r");
  const raw = Buffer.alloc(frameBytes);
  try {
    let pixelIndex = 0;
    for (let frame = 0; frame < frameCount; frame++) {
      readExact(fd, raw);
      for (let p = 0; p < frameBytes; p += 3, pixelIndex++) {
        if (pixelIndex % pixelStride !== 0) continue;
        const b = raw[p] ?? 0;
        const g = raw[p + 1] ?? 0;
        const r = raw[p + 2] ?? 0;
        const key = ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
        counts[key] = (counts[key] ?? 0) + 1;
        sumR[key] = (sumR[key] ?? 0) + r;
        sumG[key] = (sumG[key] ?? 0) + g;
        sumB[key] = (sumB[key] ?? 0) + b;
      }
    }
  } finally {
    closeSync(fd);
  }
  return medianCut(histogramToBuckets(counts, sumR, sumG, sumB));
}

function lzwEncode(indices: Uint8Array, minCodeSize: number): Uint8Array {
  const clearCode = 1 << minCodeSize;
  const eoiCode = clearCode + 1;
  let codeSize = minCodeSize + 1;
  let nextCode = eoiCode + 1;
  const dict = new Map<number, number>();
  const bytes: number[] = [];
  let bitBuffer = 0;
  let bitCount = 0;

  const emit = (code: number): void => {
    bitBuffer |= code << bitCount;
    bitCount += codeSize;
    while (bitCount >= 8) {
      bytes.push(bitBuffer & 0xff);
      bitBuffer >>>= 8;
      bitCount -= 8;
    }
  };

  emit(clearCode);
  if (indices.length === 0) {
    emit(eoiCode);
    if (bitCount > 0) bytes.push(bitBuffer & 0xff);
    return Uint8Array.from(bytes);
  }

  let prefix = indices[0] ?? 0;
  for (let i = 1; i < indices.length; i++) {
    const k = indices[i] ?? 0;
    const key = prefix * 256 + k;
    const existing = dict.get(key);
    if (existing !== undefined) {
      prefix = existing;
      continue;
    }
    emit(prefix);
    if (nextCode < 4096) {
      dict.set(key, nextCode);
      nextCode++;
      // The decoder lags one dictionary entry behind the encoder, so the
      // width increases only after nextCode exceeds the current bit capacity.
      if (nextCode > (1 << codeSize) && codeSize < 12) codeSize++;
    } else {
      emit(clearCode);
      dict.clear();
      codeSize = minCodeSize + 1;
      nextCode = eoiCode + 1;
    }
    prefix = k;
  }
  emit(prefix);
  emit(eoiCode);
  if (bitCount > 0) bytes.push(bitBuffer & 0xff);
  return Uint8Array.from(bytes);
}

function readExact(fd: number, buffer: Buffer): void {
  let offset = 0;
  while (offset < buffer.length) {
    const n = readSync(fd, buffer, offset, buffer.length - offset, null);
    if (n <= 0) throw new Error(`unexpected end of raw frame data (${offset}/${buffer.length})`);
    offset += n;
  }
}

function writeAll(fd: number, data: Uint8Array): void {
  let offset = 0;
  while (offset < data.length) {
    offset += writeSync(fd, data, offset, data.length - offset, null);
  }
}

function writeLzwBlocks(fd: number, lzw: Uint8Array, minCodeSize: number): void {
  writeAll(fd, Uint8Array.from([minCodeSize]));
  for (let offset = 0; offset < lzw.length; offset += 255) {
    const chunk = lzw.subarray(offset, Math.min(lzw.length, offset + 255));
    writeAll(fd, Uint8Array.from([chunk.length]));
    writeAll(fd, chunk);
  }
  writeAll(fd, Uint8Array.from([0]));
}

export function writeAnimatedGifFromRaw(options: {
  rawPath: string;
  outPath: string;
  width: number;
  height: number;
  frameCount: number;
  delayCs: number;
}): void {
  const { rawPath, outPath, width, height, frameCount, delayCs } = options;
  if (width <= 0 || height <= 0 || frameCount <= 0) throw new Error("invalid GIF dimensions or frame count");
  const frameBytes = width * height * 3;
  const { palette, count: paletteCount } = buildAdaptivePalette(rawPath, width, height, frameCount);
  const palR = new Uint8Array(PALETTE_SIZE);
  const palG = new Uint8Array(PALETTE_SIZE);
  const palB = new Uint8Array(PALETTE_SIZE);
  for (let i = 0; i < PALETTE_SIZE; i++) {
    palR[i] = palette[i * 3 + 0] ?? 0;
    palG[i] = palette[i * 3 + 1] ?? 0;
    palB[i] = palette[i * 3 + 2] ?? 0;
  }
  // Nearest-colour cache keyed by 6-bit RGB; avoids a 256-entry search per pixel.
  const cache = new Int16Array(1 << 18).fill(-1);
  const mapColor = (r: number, g: number, b: number): number => {
    const key = ((r >> 2) << 12) | ((g >> 2) << 6) | (b >> 2);
    const cached = cache[key] ?? -1;
    if (cached >= 0) return cached;
    let best = 0;
    let bestDist = Number.POSITIVE_INFINITY;
    for (let i = 0; i < paletteCount; i++) {
      const dr = r - (palR[i] ?? 0);
      const dg = g - (palG[i] ?? 0);
      const db = b - (palB[i] ?? 0);
      const dist = dr * dr + dg * dg + db * db;
      if (dist < bestDist) {
        bestDist = dist;
        best = i;
        if (dist === 0) break;
      }
    }
    cache[key] = best;
    return best;
  };

  const inFd = openSync(rawPath, "r");
  const outFd = openSync(outPath, "w");
  try {
    const header = Buffer.alloc(13 + palette.length);
    header.write("GIF89a", 0, "ascii");
    header.writeUInt16LE(width, 6);
    header.writeUInt16LE(height, 8);
    header[10] = 0xf7; // global color table, 256 entries
    header[11] = 0;
    header[12] = 0;
    header.set(palette, 13);
    writeAll(outFd, header);

    // NETSCAPE2.0 loop extension (loop forever).
    writeAll(outFd, Uint8Array.from([0x21, 0xff, 0x0b, 0x4e, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2e, 0x30, 0x03, 0x01, 0x00, 0x00, 0x00]));

    const raw = Buffer.alloc(frameBytes);
    const indices = new Uint8Array(width * height);
    for (let frame = 0; frame < frameCount; frame++) {
      readExact(inFd, raw);
      for (let p = 0, i = 0; p < frameBytes; p += 3, i++) {
        indices[i] = mapColor(raw[p + 2] ?? 0, raw[p + 1] ?? 0, raw[p] ?? 0);
      }
      const gce = Buffer.from([0x21, 0xf9, 0x04, 0x04, 0x00, 0x00, 0x00, 0x00]);
      gce.writeUInt16LE(delayCs, 4);
      writeAll(outFd, gce);
      const descriptor = Buffer.alloc(10);
      descriptor[0] = 0x2c;
      descriptor.writeUInt16LE(width, 5);
      descriptor.writeUInt16LE(height, 7);
      writeAll(outFd, descriptor);
      writeLzwBlocks(outFd, lzwEncode(indices, 8), 8);
    }
    writeAll(outFd, Uint8Array.from([0x3b]));
  } finally {
    closeSync(inFd);
    closeSync(outFd);
  }
}
