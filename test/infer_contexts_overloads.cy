long retL()
  return (1 << 40) + 5

ulong retUL()
  return ~0

double retD()
  return 1 / 2 + 2.5

log(retL())
# 1099511627781
log(retUL())
# 18446744073709551615
log(retD())
# 3

long aL = 1 << 40
aL += (1 << 32) + 1
log(aL)
# 1103806595073
log(aL + (1 << 32))
# 1108101562369
log((1 << 32) + aL)
# 1108101562369

ulong aUL = 1 << 63
log(aUL == (1 << 63))
# 1
log((1 << 63) == aUL)
# 1

log((long)(1 << 40))
# 1099511627776
log((double)(1 / 2))
# 0.5

uint[] arrU = [1 + 1, 0xFFFFFFFF]
log(arrU[1])
# 4294967295
double[] arrD = [1 / 2, 1.5 + 2]
log(arrD[0])
# 0.5

void pick(int x)
  log("int:" + x)
void pick(uint x)
  log("uint:" + x)
void pick(long x)
  log("long:" + x)
void pick(ulong x)
  log("ulong:" + x)
void pick(float x)
  log("float:" + x)
void pick(double x)
  log("double:" + x)

uint vu = 2
ulong vul = 4
double vd = 2.5
pick(10)
# int:10
pick(1.5)
# float:1.5
pick(vu)
# uint:2
pick(vul)
# ulong:4
pick(vd)
# double:2.5

void onlyU(uint x)
  log("onlyU:" + x)
void onlyU(string s)
  log("str")

void onlyL(long x)
  log("onlyL:" + x)
void onlyL(string s)
  log("str")

void onlyUL(ulong x)
  log("onlyUL:" + x)
void onlyUL(string s)
  log("str")

void onlyD(double x)
  log("onlyD:" + x)
void onlyD(string s)
  log("str")

onlyU(10 + 20)
# onlyU:30
onlyL((1 << 40) + 1)
# onlyL:1099511627777
onlyUL(~0)
# onlyUL:18446744073709551615
onlyD(1 / 2)
# onlyD:0.5

class Store
  long total

  void __init__(long init)
    this.total = init

  long __add__(long rhs)
    return total + rhs

  void __get__(long idx)
    log("getL:" + idx)
  void __get__(string k)
    log("getS")

  void __set__(long idx, ulong val)
    log("set:" + idx + "=" + val)
  void __set__(string k, string v)
    log("setS")

Store st = Store(1 << 40)
log(st + (1 << 32))
# 1103806595072
st[1 << 35]
# getL:34359738368
st[1 << 32] = ~0
# set:4294967296=18446744073709551615
