class DefaultInit
    int x = 5
    int y = getX() + 3
    int z = (x = x + 2) + y

    int getX()
        return x

class MultiInit
    int x = 10
    int y = getX() + 5
    int z = (x = x + 1) + getY()

    int getX()
        return x

    int getY()
        return y

    void __init__()
        x = x + 100

    void __init__(int a)
        x = x + a

    void __init__(int a, int b)
        x = x + a + b

class GenericInit<T>
    T value = defaultValue()
    int count = increment()

    T defaultValue()
        return value

    int increment()
        count = count + 1
        return count

    void __init__(T v, int extra)
        value = v
        count = count + extra

DefaultInit d = DefaultInit()
log("" + d.x + "," + d.y + "," + d.z)

MultiInit m0 = MultiInit()
log("" + m0.x + "," + m0.y + "," + m0.z)

MultiInit m1 = MultiInit(7)
log("" + m1.x + "," + m1.y + "," + m1.z)

MultiInit m2 = MultiInit(3, 4)
log("" + m2.x + "," + m2.y + "," + m2.z)

GenericInit<int> g = GenericInit<int>(42, 9)
log("" + g.value + "," + g.count)

# 7,8,15
# 111,15,26
# 18,15,26
# 18,15,26
# 42,10
