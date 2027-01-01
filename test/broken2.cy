Map<string, string> parseQuery(string query)
    Map<string, string> result = Map<string, string>()

    string[] pairs = query.split("&")
    for string pair in pairs
        string[] parts = pair.split("=")

        if parts.length == 2
            result.insert(parts[0], parts[1])

    return result

class Entry<K, V>
    K key
    V value
    Entry<K, V> next

    void __init__(K key, V value, Entry<K, V> next)
        this.key = key
        this.value = value
        this.next = next


class Map<K, V>
    Entry<K, V>[] buckets
    int bucketCount
    int size

    void __init__()
        bucketCount = 64
        size = 0

        for int i = 0; i < bucketCount; i++
            buckets.push(null)

    void __set__(K key, V value)
        insert(key, value)

    V __get__(K key)
        return get(key)

    ulong hash(K key)
        ulong hash = key.hash() % (ulong)buckets.length

        if hash < 0
            hash = hash * -1
        
        return hash

    void insert(K key, V value)
        void resize()
            Entry<K, V>[] oldBuckets = buckets
            bucketCount = bucketCount * 2
            size = 0

            for int i = 0; i < bucketCount; i++
                buckets.push(null)

            for int i = 0; i < oldBuckets.length; i++
                Entry<K, V> current = oldBuckets[i]
                while current != null
                    Entry<K, V> nextEntry = current.next
                    insert(current.key, current.value)
                    current = nextEntry

        ulong index = hash(key)
        Entry<K, V> head = buckets[index]
        Entry<K, V> current = head

        while current != null
            if current.key == key
                current.value = value
                return
            
            current = current.next
    
        Entry<K, V> newEntry = Entry<K, V>(key, value, head)
        buckets[index] = newEntry
        size = size + 1
    
        float threshold = 0.75
        if size > bucketCount * threshold
            resize()

    bool contains(K key)
        ulong index = hash(key)
        Entry<K, V> current = buckets[index]

        while current != null
            if current.key == key
                return true

            current = current.next

        return false

    V get(K key)
        ulong index = hash(key)
        Entry<K, V> current = buckets[index]

        while current != null
            if current.key == key
                return current.value

            current = current.next
    
        current = null
        return current.value

    void remove(K key)
        ulong index = hash(key)
        Entry<K, V> current = buckets[index]
        Entry<K, V> prev = null

        while current != null
            if current.key == key
                if prev == null
                    buckets[index] = current.next
                else
                    prev.next = current.next
                
                size = size - 1
                return
        
            prev = current
            current = current.next


Map<string, string> queries = parseQuery("id=")

if not queries.contains("id")
    return
