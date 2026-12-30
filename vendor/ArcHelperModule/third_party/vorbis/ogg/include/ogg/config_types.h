/* 手写的 libogg 配置头（原本由 autotools/cmake 生成）。
 * Android/arm64：整型宽度固定，直接用 <stdint.h> 即可。 */
#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

#include <stdint.h>

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif /* __CONFIG_TYPES_H__ */
