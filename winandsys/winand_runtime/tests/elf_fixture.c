static int bias = 7;
static int* volatile value = &bias;

#ifdef WINAND_BIONIC_FIXTURE
extern __SIZE_TYPE__ strlcpy(char*, const char*, __SIZE_TYPE__);
extern unsigned long getauxval(unsigned long);
#endif

__attribute__((visibility("default"))) int fixture_answer(int tens, int ones) {
#ifdef WINAND_BIONIC_FIXTURE
    char buffer[3];
    if (strlcpy(buffer, "abc", sizeof(buffer)) != 3 ||
        buffer[0] != 'a' || buffer[1] != 'b' || buffer[2] != 0)
        return 93;
    if (getauxval(6) < 4096)
        return 96;
#endif
    return tens * 10 + ones + *value;
}
