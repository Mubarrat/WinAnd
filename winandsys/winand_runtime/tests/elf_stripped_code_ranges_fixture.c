__attribute__((noinline)) static int hidden_local_function(int value) {
	volatile int input = value;
	return input * 3 + 1;
}

__attribute__((visibility("default"), noinline)) int fixture_stripped_entry(int value) {
	return hidden_local_function(value) + 2;
}
