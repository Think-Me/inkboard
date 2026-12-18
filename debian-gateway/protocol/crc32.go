package protocol

import "hash/crc32"

// CRC32 IEEE（多项式 0xEDB88320），与固件 zlib 实现结果一致（单 plane）
func crc32IEEE(data []byte) uint32 {
	return crc32.ChecksumIEEE(data)
}
