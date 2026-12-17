#include <cstdio>
struct Node {
	long long value;
	Node *next = nullptr;
	explicit Node(long long v) : value(v) {}
};
struct Stack {
	Node *head = nullptr;
	void push(long long v) { Node *n = new Node(v); n->next = head; head = n; }
	long long sum() { long long t = 0; for (Node *c = head; c; c = c->next) t += c->value; return t; }
};
int main() {
	Stack s;
	for (long long i = 0; i < 3000000; i++) s.push(i);
	printf("%lld\n", s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum());
	return 0;
}
