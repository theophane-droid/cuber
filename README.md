# Build MBC


## 1. Windows target :

First install dependancies :

```
choco install cmake pkgconfiglite mingw make git -y
```

Then build:

```
cmake -G "MinGW Makefiles" -DLIBFFI_STATIC_LIB="./vendor/win/x64/libffi.a" -DLIBFFI_INCLUDE_DIRS="C:/Users/theo/mbc/include"
make
```
