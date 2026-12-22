# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
# 不支持元类, 所以ABC只是普通的类, 抽象方法不会阻止创建对象
class ABCMeta(type):
    pass

class ABC:
    pass

def abstractmethod(func):
    return func
