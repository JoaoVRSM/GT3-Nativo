import zlib
import struct
import sys

def analyze_png(path):
    with open(path, 'rb') as f:
        sig = f.read(8)
        assert sig == b'\x89PNG\r\n\x1a\n', "Invalid PNG signature"
        
        idat_parts = []
        width = height = None
        color_type = None
        
        while True:
            chunk_len_bytes = f.read(4)
            if not chunk_len_bytes:
                break
            chunk_len = struct.unpack('>I', chunk_len_bytes)[0]
            chunk_type = f.read(4)
            chunk_data = f.read(chunk_len)
            crc = f.read(4)
            
            if chunk_type == b'IHDR':
                width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack('>IIBBBBB', chunk_data)
                print(f"IHDR: {width}x{height}, bit_depth={bit_depth}, color_type={color_type}, interlace={interlace}")
            elif chunk_type == b'IDAT':
                idat_parts.append(chunk_data)
            elif chunk_type == b'IEND':
                break
                
    raw = zlib.decompress(b''.join(idat_parts))
    bytes_per_pixel = 4 if color_type == 6 else 3
    stride = 1 + width * bytes_per_pixel
    print(f"Decompressed IDAT: {len(raw)} bytes, expected {stride * height}")
    
    active_rows = []
    total_active_pixels = 0
    top_half_pixels = 0
    bottom_half_pixels = 0
    
    for y in range(height):
        row_start = y * stride
        filter_byte = raw[row_start]
        row_pixels = raw[row_start + 1 : row_start + stride]
        # Count non-black pixels in row
        non_black = 0
        for x in range(width):
            px = row_pixels[x * bytes_per_pixel : (x + 1) * bytes_per_pixel]
            r, g, b = px[0], px[1], px[2]
            if (r, g, b) != (0, 0, 0):
                non_black += 1
        if non_black > 0:
            active_rows.append((y, non_black))
            total_active_pixels += non_black
            if y < height // 2:
                top_half_pixels += non_black
            else:
                bottom_half_pixels += non_black
                
    print(f"Total active rows: {len(active_rows)} / {height}")
    print(f"Total active pixels: {total_active_pixels}")
    print(f"Top half active pixels: {top_half_pixels}")
    print(f"Bottom half active pixels: {bottom_half_pixels}")
    if active_rows:
        print(f"First 10 active rows: {active_rows[:10]}")
        print(f"Last 10 active rows: {active_rows[-10:]}")

if __name__ == '__main__':
    analyze_png(sys.argv[1] if len(sys.argv) > 1 else 'logs/teste-frame-race-full-hud-v2.png')
