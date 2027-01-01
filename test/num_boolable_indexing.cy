uint uZero = 0
uint uMax = 0xFFFFFFFF
long oneL = 1
long lHiOnly = oneL << 32
long lZero = 0
ulong oneUL = 1
ulong ulTop = oneUL << 63
ulong ulZero = 0

if uMax
  log("uMax")
# uMax
if uZero
  log("BAD")
if lHiOnly
  log("lHiOnly")
# lHiOnly
if !lHiOnly
  log("BAD")
if ulTop
  log("ulTop")
# ulTop
if ulZero
  log("BAD")

log(true and lHiOnly)
# 1
log(false or ulTop)
# 1
log(lHiOnly ? 11 : 22)
# 11

uint n = 2
while n
  log(n)
  n -= 1
# 2
# 1

uint[] ua = [10, 0xFFFFFFFF]
ua.push(42)
log((string)ua)
# [10, 4294967295, 42]

long[] la = [10000000000, -20000000000]
log(la[1])
# -20000000000

ulong[] ula = [0, 10000000000]
log(ula.pop())
# 10000000000

double[] da = [1.5, 3.625]
log("" + da[1])
# 3.625

string s = "abcdef"
int[] nums = [100, 200, 300, 400, 500]
uint idxU = 2
long idxL = 3
ulong idxUL = 4

log((string)s[idxU])
# c
log((string)s[idxL])
# d
log((string)s[idxUL])
# e

log(nums[idxU])
# 300
log(nums[idxL])
# 400
log(nums[idxUL])
# 500
nums[idxL] = 444
log(nums[3])
# 444
