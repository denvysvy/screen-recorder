#pragma once
#include <cstdint>
#include <cstring>
#include <stdexcept>
extern "C" {
#include <libavutil/imgutils.h>
}

// D3D11 RowPitch includes driver padding. Never read or copy that padding.
inline void copy_rows(uint8_t* dst, int dst_pitch, const uint8_t* src, int src_pitch,
                      int row_bytes, int rows) {
    if (!src || !dst || row_bytes <= 0 || rows <= 0 ||
        src_pitch < row_bytes || dst_pitch < row_bytes)
        throw std::invalid_argument("Invalid mapped image stride");
    // FFmpeg can use streaming loads on x86 for write-combined mappings.
    // Avoid reading even a partial cache line beyond the visible row.
    if (!(reinterpret_cast<uintptr_t>(dst)%64 || reinterpret_cast<uintptr_t>(src)%64 ||
          dst_pitch%64 || src_pitch%64 || row_bytes%64)) {
        av_image_copy_plane_uc_from(dst,dst_pitch,src,src_pitch,row_bytes,rows);
        return;
    }
    if (src_pitch == row_bytes && dst_pitch == row_bytes) {
        std::memcpy(dst, src, size_t(rows)*row_bytes);
        return;
    }
    for (int row=0; row<rows; ++row)
        std::memcpy(dst+size_t(row)*dst_pitch, src+size_t(row)*src_pitch, row_bytes);
}

inline void copy_nv12(uint8_t* y, int y_stride, uint8_t* uv, int uv_stride,
                      const uint8_t* src, int pitch, int width, int height) {
    if (width%2 || height%2) throw std::invalid_argument("NV12 needs even dimensions");
    copy_rows(y,y_stride,src,pitch,width,height);
    // Staging is allocated at the exact visible height, without extra rows.
    copy_rows(uv,uv_stride,src+size_t(pitch)*height,pitch,width,height/2);
}
