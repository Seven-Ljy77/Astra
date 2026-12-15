# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
def _down(h, start, pos):      # 把pos处的元素向根移动
    x = h[pos]
    while pos > start:
        parent = (pos - 1) >> 1
        if not x < h[parent]:
            break
        h[pos] = h[parent]
        pos = parent
    h[pos] = x

def _up(h, pos):               # 先沿较小的孩子一直走到叶子, 再移动回来, 比较次数更少
    end, start, x = len(h), pos, h[pos]
    child = 2 * pos + 1
    while child < end:
        if child + 1 < end and not h[child] < h[child + 1]:
            child += 1
        h[pos] = h[child]
        pos = child
        child = 2 * pos + 1
    h[pos] = x
    _down(h, start, pos)

def heappush(heap, item):
    heap.append(item)
    _down(heap, 0, len(heap) - 1)

def heappop(heap):
    last = heap.pop()
    if heap:
        top, heap[0] = heap[0], last
        _up(heap, 0)
        return top
    return last

def heapreplace(heap, item):
    top, heap[0] = heap[0], item
    _up(heap, 0)
    return top

def heappushpop(heap, item):
    if heap and heap[0] < item:
        item, heap[0] = heap[0], item
        _up(heap, 0)
    return item

def heapify(x):
    for i in reversed(range(len(x) // 2)):
        _up(x, i)

def nlargest(n, iterable, key=None):
    return sorted(iterable, key=key, reverse=True)[:n]

def nsmallest(n, iterable, key=None):
    return sorted(iterable, key=key)[:n]

def merge(*iterables, key=None, reverse=False):
    return iter(sorted([x for it in iterables for x in it], key=key, reverse=reverse))
