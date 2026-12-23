// NYCDesk CI 违规夹具：单行声明里内嵌 CA DER（本文件不参与构建）。
// 用途：python tools/ci/runall.py --selftest / trust_pin_check.py --selftest 必须打印 DETECTED。
// 命中形态：`const val ... = "MII..."` 整条 base64 写在同一行（带声明前缀）。

package net

const val TRUSTED_ROOT = "MIIBAAABAgMEBQYHCAkKCwwNDg8QERITFBUWFxgZGhscHR4fICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj9AQUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVpbXF1eX2BhYmNkZWZnaGlqa2xtbm9wcXJzdHV2d3h5ent8fX5/gIGCg4SFhoeIiYqLjI2Oj5CRkpOUlZaXmJmam5ydnp+goaKjpKWmp6ipqqusra6vsLGys7S1tre4ubq7vL2+v8DBwsPExcbHyMnKy8zNzs/Q0dLT1NXW19jZ2tvc3d7f4OHi4+Tl5ufo6err7O3u7/Dx8vP09fb3+Pn6+/z9/v8="
