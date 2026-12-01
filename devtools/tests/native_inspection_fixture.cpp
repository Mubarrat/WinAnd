#include <windows.h>
#include <cstdio>

struct Pair { int first, second; };

__declspec(noinline) int Work(int input) {
    std::printf("result: %d\n", input);
    return input;
}

int main() {
    Pair data{7,9};
    int numbers[]{2,4,6};
    int* pointer = &data.first;
    volatile int watched = 0;
    int x = 10;
    for (int i = 0; i < 3; ++i) {
        watched = watched + i; // logpoint
        x += i; // conditional breakpoint
    }
    watched = x; // hardware watchpoint
    ::Sleep(1500);
    return Work(data.first + numbers[1] + *pointer + watched) == 0;
}
