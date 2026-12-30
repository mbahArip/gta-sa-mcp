import { closeSync, openSync, readSync, writeSync } from "node:fs";

// 6x6x6 web-safe palette (216 colours, padded to 256 entries).
const PALETTE_ENTRIES = 256;
const palette = Buffer.alloc(PALETTE_ENTRIES * 3);
for (let i = 0; i < 216; i++) {
  const r = Math.floor(i / 36);
  const g = Math.floor((i % 36) / 6);
  const b = i % 6;
  palette[i * 3 + 0] = Math.round((r * 255) / 5);
  palette[i * 3 + 1] = Math.round((g * 255) / 5);
  palette[i * 3 + 2] = Math.round((b * 255) / 5);
}

function colorIndex(r: number, g: number, b: number): number {
  const r5 = Math.min(5, Math.round(r / 51));
  const g5 = Math.min(5, Math.round(g / 51));
  const b5 = Math.min(5, Math.round(b / 51));
  return r5 * 36 + g5 * 6 + b5;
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
    palette.copy(header, 13);
    writeAll(outFd, header);

    // NETSCAPE2.0 loop extension (loop forever).
    writeAll(outFd, Uint8Array.from([0x21, 0xff, 0x0b, 0x4e, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2e, 0x30, 0x03, 0x01, 0x00, 0x00, 0x00]));

    const raw = Buffer.alloc(frameBytes);
    const indices = new Uint8Array(width * height);
    for (let frame = 0; frame < frameCount; frame++) {
      readExact(inFd, raw);
      for (let p = 0, i = 0; p < frameBytes; p += 3, i++) {
        indices[i] = colorIndex(raw[p + 2] ?? 0, raw[p + 1] ?? 0, raw[p] ?? 0);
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
