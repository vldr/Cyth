double def
log(def)
# 0

double a = 1.5
double b = 2.25
log(a + b)
# 3.75
log(b - a)
# 0.75
log(a * b)
# 3.375
log(b / a)
# 1.5
log(-a)
# -1.5

double p = 1.5
log(p++)
# 1.5
log(++p)
# 3.5
log(--p)
# 2.5

double pi = 3.625
log("" + pi)
# 3.625

double tiny = 1.0000000001
log(tiny > 1.0)
# 1
log(tiny == 1.0)
# 0

double dLarge = 9007199254740992.0
double dPrev = 9007199254740991.0
log(dLarge - dPrev == 1.0)
# 1

double pos0 = 0.0
double neg0 = -0.0
log(pos0 == neg0)
# 1

double posInf = inf
double negInf = -inf
double notNum = nan
log(posInf > 1000000000000.0)
# 1
log(negInf < -1000000000000.0)
# 1
log(notNum == notNum)
# 0
log(notNum != notNum)
# 1
log(notNum < 1.0)
# 0
