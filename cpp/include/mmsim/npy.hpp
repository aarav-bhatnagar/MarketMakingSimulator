#pragma once
// Minimal NumPy .npy (format v1.0) writer for 2-D little-endian float64 C-order arrays.
// Standard C++ only (std::ofstream), no OS calls. Spec:
// https://numpy.org/doc/stable/reference/generated/numpy.lib.format.html
//
// Layout: "\x93NUMPY" | major=1 | minor=0 | uint16 LE header_len | ASCII dict header,
// space-padded and '\n'-terminated so that 10 + header_len is a multiple of 64 | data.

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>

namespace mmsim {

// Returns the full preamble (magic + version + length + padded dict) for shape (rows, cols).
inline std::string npy_header_f8(std::uint64_t rows, std::uint64_t cols) {
    std::string dict = "{'descr': '<f8', 'fortran_order': False, 'shape': (" + std::to_string(rows) + ", " +
                       std::to_string(cols) + "), }";
    const std::size_t pre = 10;  // magic(6) + version(2) + header_len(2)
    std::size_t total = pre + dict.size() + 1;  // + '\n'
    const std::size_t pad = (64 - total % 64) % 64;
    dict.append(pad, ' ');
    dict.push_back('\n');
    const auto hlen = static_cast<std::uint16_t>(dict.size());
    std::string out = "\x93NUMPY";
    out.push_back('\x01');
    out.push_back('\x00');
    out.push_back(static_cast<char>(hlen & 0xFF));
    out.push_back(static_cast<char>(hlen >> 8));
    out += dict;
    return out;
}

// Writes rows x cols doubles (row-major) as a .npy file. Returns false on I/O failure.
inline bool write_npy_f8(const std::string& path, const double* data, std::uint64_t rows, std::uint64_t cols) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const std::string h = npy_header_f8(rows, cols);
    f.write(h.data(), static_cast<std::streamsize>(h.size()));
    const std::uint64_t bytes = rows * cols * sizeof(double);
    if (bytes) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(bytes));
    f.close();
    return !f.fail();
}

}  // namespace mmsim
