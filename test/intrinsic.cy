float a = 12.0

log(a.hash())
# 1094713344

ulong(float) float_hash = a.hash
log(float_hash(a))
# 1094713344


int b = 12
log(b.hash())
# 12

ulong(int) int_hash = b.hash
log(int_hash(b))
# 12


float c = 64.0

log(c.sqrt())
# 8

float(float) float_sqrt = c.sqrt
log(float_sqrt(c))
# 8