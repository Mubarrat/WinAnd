public class ExceptionDemo {
    static class Parent { int inherited = 17; }
    static class Item extends Parent { int number = 42; String text = "hello"; }
    static void test() {
        Item item = new Item();
        int[] numbers = {3, 5, 7};
        Item[] items = {item, null};
        try { throw new IllegalArgumentException("caught"); } catch (IllegalArgumentException ignored) {}
        System.out.println(item.number + numbers[1] + items.length);
        item.number += 1;
        throw new IllegalStateException("uncaught");
    }
    public static void main(String[] args) { test(); }
}
