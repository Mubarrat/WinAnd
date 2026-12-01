#include <cstdio>
__declspec(noinline) int inner(int n) {
    int value = n + 1;
    return value * 2;
}
__declspec(noinline) int outer() {
    int x = 1;
    x = inner(x);
    x++;
    return x;
}
int main() {
    std::printf("%d\n", outer());
}
