uint def
log(def)
# 0

int neg = -16
log(neg >> 1)
# -8

int a = -7
log(a / 2)
# -3
log(a % 2)
# -1

uint zero = 0
uint one = 1
uint hi = 0x80000000
uint max = 0xFFFFFFFF
uint mid = 0x7FFFFFFF

log(zero - one)
# 4294967295
log(max + one)
# 0
log(max / 2)
# 2147483647
log(max % 10)
# 5

log(~zero)
# 4294967295
log(hi >> 1)
# 1073741824
log(max >> 31)
# 1

uint m = 0x80000000
m >>= 1
log(m)
# 1073741824

log(max > zero)
# 1
log(hi > mid)
# 1
log(zero < max)
# 1
log(max >= hi)
# 1
log(zero <= max)
# 1
log(max < zero)
# 0

uint p = 0
log(--p)
# 4294967295
log(++p)
# 0
