.echo
CREATE TABLE people (id INT PRIMARY KEY, name TEXT NOT NULL, age INT, city TEXT DEFAULT 'Oslo', vip BOOL);
CREATE TABLE orders (id INT PRIMARY KEY, person INT, item TEXT, price REAL, qty INT DEFAULT 1);
INSERT INTO people (id, name, age, vip) VALUES (1, 'Ann', 31, true), (2, 'Bob', 25, false), (3, 'Cy', NULL, NULL);
INSERT INTO people VALUES (4, 'Dee ''D''', 44, 'Lima', true);
INSERT INTO orders (id, person, item, price, qty) VALUES
   (10, 1, 'pen', 1.5, 10), (11, 1, 'ink', 7, 2), (12, 2, 'pad', 3.25, 1),
   (13, 4, 'pen', 1.5, 3), (14, 9, 'cap', 12.0, 1);
SELECT * FROM people;
SELECT name, age + 1 AS next, age IS NULL FROM people WHERE age > 24 OR age IS NULL ORDER BY age DESC, name;
SELECT p.name, o.item, o.price * o.qty AS cost FROM people p JOIN orders o ON o.person = p.id ORDER BY cost DESC;
SELECT p.name, COUNT(o.id) AS n, SUM(o.price * o.qty) FROM people p LEFT JOIN orders o ON o.person = p.id GROUP BY p.id, p.name HAVING COUNT(o.id) < 2 ORDER BY 1;
SELECT DISTINCT item FROM orders ORDER BY item;
SELECT COUNT(*), COUNT(age), AVG(age), MIN(name), MAX(age), COUNT(DISTINCT vip) FROM people;
SELECT CASE WHEN price > 5 THEN 'dear' WHEN price > 2 THEN 'fair' ELSE 'cheap' END AS class, COUNT(*) FROM orders GROUP BY CASE WHEN price > 5 THEN 'dear' WHEN price > 2 THEN 'fair' ELSE 'cheap' END ORDER BY 2 DESC, class;
EXPLAIN SELECT * FROM people WHERE id = 2 AND age > 3;
EXPLAIN SELECT * FROM people p, orders o WHERE p.id = o.person;
BEGIN;
UPDATE people SET age = age + 1, city = UPPER(city) WHERE vip;
DELETE FROM orders WHERE item LIKE 'p%';
SELECT id, age, city FROM people;
SELECT COUNT(*) FROM orders;
ROLLBACK;
SELECT id, age, city FROM people;
SELECT id FROM orders ORDER BY id;
CREATE UNIQUE INDEX one_item ON orders (item);
CREATE INDEX items ON orders (item);
SELECT id FROM orders WHERE item = 'pen';
EXPLAIN SELECT id FROM orders WHERE 'pen' = item;
.schema
.save work/shop.db
DROP TABLE orders;
.tables
.open work/shop.db
.tables
SELECT SUBSTR(name, 1, 2) || '.' AS short, LENGTH(name), COALESCE(age, -1), TYPEOF(age), ROUND(10.0 / 3, 3), 7 / 2, 7 % 4, -age FROM people WHERE id IN (1, 3, 4) ORDER BY id LIMIT 2 OFFSET 1;
SELECT CAST('12' AS INT) + 1, CAST(3.9 AS INT), CAST(true AS TEXT), NULLIF(1, 1.0), 1 = 1.0, NULL = NULL, NOT NULL, 5 BETWEEN 1 AND 5, 'a' NOT IN ('b', NULL);
SELECT 9223372036854775807 + 1, 1e3, .5;
