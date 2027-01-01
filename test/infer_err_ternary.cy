bool t = true
bool f = false
long varL = 100
double varD = 1.5

double terD = f ? 1 : 2.5
log(t ? 10 + 20 : varL)
log(f ? varD : 1 + 2)

#! 6:17-6:26 The ternary true type 'int' doesn't match the false type 'float'.
#! 7:7-7:23 The ternary true type 'int' doesn't match the false type 'long'.
