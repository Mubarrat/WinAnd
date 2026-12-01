public class Demo {
    static int inner(int n) {
        int value = n + 1;
        return value * 2;
    }
    static int outer() {
        int x = 1;
        x = inner(x);
        x++;
        return x;
    }
    public static void main(String[] args) {
        System.out.println(outer());
    }
}
