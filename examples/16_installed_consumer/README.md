# Example 16: Independent Installed-Package Consumer

Demonstrates consuming Clio from an external CMake project using `find_package(clio REQUIRED)`.

## Install Clio and Build Consumer

```bash
# 1. Build and install Clio into a local prefix:
cmake --preset host-debug
cmake --build --preset host-debug
cmake --install build/host-debug --prefix /tmp/clio-prefix

# 2. Configure, build, and run this independent consumer:
cmake -S examples/16_installed_consumer -B /tmp/clio-consumer-build -G Ninja \
    -DCMAKE_PREFIX_PATH=/tmp/clio-prefix
cmake --build /tmp/clio-consumer-build
/tmp/clio-consumer-build/clio_installed_consumer
```
