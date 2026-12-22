// Populate the sidebar
//
// This is a script, and not included directly in the page, to control the total size of the book.
// The TOC contains an entry for each page, so if each page includes a copy of the TOC,
// the total size of the page becomes O(n**2).
class MDBookSidebarScrollbox extends HTMLElement {
    constructor() {
        super();
    }
    connectedCallback() {
        this.innerHTML = '<ol class="chapter"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="index.html">The y-- Book</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch01.html">Chapter 1: Getting Started</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_1.html">1.1 What y-- is</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_2.html">1.2 Installing y--</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_3.html">1.3 Hello, world</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_4.html">1.4 Running a program and reading the runner&#39;s output</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_5.html">1.5 The interactive shell</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_6.html">1.6 Compiling to bytecode</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_7.html">1.7 A note on style used in this book</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_8.html">1.8 A guided tour: the lap timer</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_9.html">1.9 Reading a diagnostic</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s1_10.html">1.10 Where to go next</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch02.html">Chapter 2: How y-- Is Designed</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_1.html">2.1 The three promises</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_2.html">2.2 Program structure</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_3.html">2.3 From source text to running program</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_4.html">2.4 What runs when</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_5.html">2.5 Late binding</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_6.html">2.6 Values and memory</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_7.html">2.7 How the design shapes the way you write programs</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_8.html">2.8 Comparisons with other languages</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s2_9.html">2.9 Summary of the design</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch03.html">Chapter 3: Lexical Structure and Expressions</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_1.html">3.1 Source text, whitespace and statement boundaries</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_2.html">3.2 Comments</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_3.html">3.3 Identifiers and keywords</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_4.html">3.4 Literals</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_5.html">3.5 Arithmetic operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_6.html">3.6 Comparison operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_7.html">3.7 Equality: ==, !=, === and !==</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_8.html">3.8 Logical operators and truthiness</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_9.html">3.9 Bitwise operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_10.html">3.10 Unary, prefix and postfix operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_11.html">3.11 is, is not, is in and is not in</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_12.html">3.12 The conditional expression and ranges</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_13.html">3.13 Operator precedence</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_14.html">3.14 Assignment, compound assignment, increment and decrement</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_15.html">3.15 Macros with &lt;&gt;</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_16.html">3.16 Sharp edges (summary)</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s3_17.html">3.17 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch04.html">Chapter 4: Variables, Types and Constness</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_1.html">4.1 Declaring and assigning variables</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_2.html">4.2 The primitive types</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_3.html">4.3 Converting between types</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_4.html">4.4 Type locking with :=</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_5.html">4.5 Typed declarations and type specs</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_6.html">4.6 Scope and lifetime</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_7.html">4.7 Removing a value: delete</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_8.html">4.8 Constness</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_9.html">4.9 Putting it together: a stock keeper</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s4_10.html">4.10 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch05.html">Chapter 5: Ownership, Copies and References</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_1.html">5.1 Three ways to hand a value around</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_2.html">5.2 Plain assignment is a shallow copy</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_3.html">5.3 What is inside a shallow copy: shared elements</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_4.html">5.4 Deep copy with $</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_5.html">5.5 Copy hooks: copy, clone and ref</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_6.html">5.6 References with @</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_7.html">5.7 References that outlive their target</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_8.html">5.8 Reference parameters</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_9.html">5.9 Returning references</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_10.html">5.10 Const references and read-only access</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_11.html">5.11 Loop variables</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_12.html">5.12 What this costs</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_13.html">5.13 Comparing with C, C++ and Rust</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_14.html">5.14 A worked example: a small inventory</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s5_15.html">5.15 Summary and rules of thumb</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch06.html">Chapter 6: Collections</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_1.html">6.1 The collection types at a glance</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_2.html">6.2 Lists</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_3.html">6.3 Tuples</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_4.html">6.4 Sets</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_5.html">6.5 Dictionaries</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_6.html">6.6 Vectors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_7.html">6.7 Ranges</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_8.html">6.8 Strings as sequences</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_9.html">6.9 Slicing</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_10.html">6.10 Functional methods</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_11.html">6.11 Comprehensions</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_12.html">6.12 Typed collections</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_13.html">6.13 Iteration patterns</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_14.html">6.14 Choosing a collection</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_15.html">6.15 Worked programs</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_16.html">6.16 Quick reference</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s6_17.html">6.17 Methods in a native build</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch07.html">Chapter 7: Control Flow</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_1.html">7.1 Conditions: what counts as true</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_2.html">7.2 if, elif and else</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_3.html">7.3 The conditional expression</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_4.html">7.4 while</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_5.html">7.5 do-while</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_6.html">7.6 The counting for loop</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_7.html">7.7 Looping over collections: for ... in</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_8.html">7.8 break, continue and skip</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_9.html">7.9 The switch statement</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_10.html">7.10 Choosing a loop, and loop patterns</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_11.html">7.11 More loop patterns</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_12.html">7.12 Lints for control flow</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s7_13.html">7.13 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch08.html">Chapter 8: Functions</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_1.html">8.1 Your first functions</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_2.html">8.2 Anatomy of a definition</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_3.html">8.3 Parameters</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_4.html">8.4 How arguments are passed</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_5.html">8.5 Typed parameters</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_6.html">8.6 Variable numbers of arguments</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_7.html">8.7 Return values</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_8.html">8.8 Overloading</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_9.html">8.9 Cached functions</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_10.html">8.10 Recursion</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_11.html">8.11 Lambdas and functions as values</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_12.html">8.12 Closures: no implicit capture, and capture lists</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_13.html">8.13 main and the program&#39;s arguments</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_14.html">8.14 Common mistakes</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s8_15.html">8.15 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch09.html">Chapter 9: Classes and Objects</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_1.html">9.1 Your first class</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_2.html">9.2 The three sections</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_3.html">9.3 Fields</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_4.html">9.4 Constructors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_5.html">9.5 Methods</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_6.html">9.6 Access control in practice</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_7.html">9.7 Objects as values</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_8.html">9.8 Inheritance</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_9.html">9.9 Multiple inheritance and the method resolution order</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_10.html">9.10 Designing with classes</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s9_11.html">9.11 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch10.html">Chapter 10: Magic Methods, Enums and Reflection</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_1.html">10.1 How magic methods work</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_2.html">10.2 Lifecycle: construct, copy, clone, reference</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_3.html">10.3 Destructors: destruct</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_4.html">10.4 Representation: display, inspect and to_string</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_5.html">10.5 Arithmetic operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_6.html">10.6 Comparison</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_7.html">10.7 Bitwise, logical and unary operators</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_8.html">10.8 Containers: counting, indexing, membership and calling</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_9.html">10.9 Iteration: traverse and advance</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_10.html">10.10 Conversions</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_11.html">10.11 Overloading dunders by type</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_12.html">10.12 Enums</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_13.html">10.13 Enums in depth</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_14.html">10.14 Reflection</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_15.html">10.15 Putting it together: a Fraction class</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_16.html">10.16 Reference: every magic method</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_17.html">10.17 Common mistakes, collected</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s10_18.html">10.18 Summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch11.html">Chapter 11: Errors and Exceptions</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_1.html">11.1 What an error is</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_2.html">11.2 The error hierarchy</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_3.html">11.3 Throwing errors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_4.html">11.4 try and catch</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_5.html">11.5 else and finally</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_6.html">11.6 Errors across function calls</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_7.html">11.7 Custom errors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_8.html">11.8 Rethrowing and wrapping</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_9.html">11.9 Warnings</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_10.html">11.10 assert</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_11.html">11.11 Designing error handling</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s11_12.html">11.12 Summary of the chapter</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch12.html">Chapter 12: Diagnostics and Lints</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_1.html">12.1 The life of a problem: what ymm checks, and in what order</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_2.html">12.2 Anatomy of a message</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_3.html">12.3 Syntax errors and recovery</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_4.html">12.4 The lints, one by one</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_5.html">12.5 &quot;Did you mean&quot;: how suggestions are chosen</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_6.html">12.6 Runtime reports and traces</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_7.html">12.7 Compile-time checks with -c</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_8.html">12.8 Writing warning-free code</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_9.html">12.9 A debugging workflow</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s12_10.html">12.10 Reference</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch13.html">Chapter 13: Modules and Built-in Functions</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_1.html">13.1 The two kinds of names: built-ins and module members</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_2.html">13.2 The import statement</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_3.html">13.3 Importing your own files</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_4.html">13.4 Built-in functions</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_5.html">13.5 External libraries</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s13_6.html">13.6 Reference tables</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch14.html">Chapter 14: The Standard Library</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_1.html">14.1 Using the modules</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_2.html">14.2 Math</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_3.html">14.3 Random</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_4.html">14.4 Time</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_5.html">14.5 Regex</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_6.html">14.6 Vector</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_7.html">14.7 System</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_8.html">14.8 Os</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_9.html">14.9 FileStream</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_10.html">14.10 Events</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_11.html">14.11 Serial</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_12.html">14.12 Socket</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_13.html">14.13 Calling C++ (cppCompile and the FFI)</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_14.html">14.14 Putting it together: a log summary</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_15.html">14.15 Process</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_16.html">14.16 Hash and Encoding</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_17.html">14.17 Csv and Json</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_18.html">14.18 Itertools</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_19.html">14.19 Collections</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_20.html">14.20 Dates, times and durations</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s14_21.html">14.21 Strict mode and native code for the new modules</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch15.html">Chapter 15: Tools, Internals and a Final Project</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_1.html">15.1 Bytecode files: .ymc and .yb</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_2.html">15.2 How the virtual machine runs your program</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_3.html">15.3 A performance guide</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_4.html">15.4 The C++ transpiler: ymm -t</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_5.html">15.5 Yenv: projects and toolchains</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_6.html">15.6 The REPL in depth</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s15_7.html">15.7 Final project: Tally, an exact calculator</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="appendix-a-keywords.html">Appendix A: Keywords</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="appendix-b-operator-precedence.html">Appendix B: Operator precedence</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="appendix-c-error-types.html">Appendix C: Error types</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="appendix-d-lints.html">Appendix D: Lints</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="appendix-e-grammar-summary.html">Appendix E: Grammar summary</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch16.html">Chapter 16: Reading and Writing Bytecode</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_1.html">16.1 Where bytecode sits</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_2.html">16.2 The layout of a .yb file</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_3.html">16.3 The stack machine</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_4.html">16.4 Reading one instruction line</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_5.html">16.5 A tour of the instruction set</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_6.html">16.6 The complete opcode reference</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_7.html">16.7 Reading compiler output</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_8.html">16.8 Writing bytecode by hand</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_9.html">16.9 The verifier: what it rejects, and why</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_10.html">16.10 Editing compiled programs</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_11.html">16.11 Common mistakes</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_12.html">16.12 Summary</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s16_13.html">16.13 Answers to the exercises</a></span></li></ol><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="ch17.html">Chapter 17: Concurrency: Tasks, Channels and Locks</a></span><ol class="section"><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_1.html">17.1 Why tasks, and what a task is here</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_2.html">17.2 Starting tasks</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_3.html">17.3 Structured join and errors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_4.html">17.4 What crosses a task boundary</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_5.html">17.5 Channels</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_6.html">17.6 select</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_7.html">17.7 Cancellation</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_8.html">17.8 Deadlocks</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_9.html">17.9 Mutex and Atomic</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_10.html">17.10 When tasks run</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_11.html">17.11 Testing with --deterministic</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_12.html">17.12 Limits of this version</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_13.html">17.13 Putting it together: a worker pool</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_14.html">17.14 Reference: flags and errors</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_15.html">17.15 Native builds and several workers</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="s17_16.html">17.16 Choosing the right tool</a></span></li><li class="chapter-item expanded "><span class="chapter-link-wrapper"><a href="exercises.html">Exercises</a></span></li></ol></li></ol>';
        // Set the current, active page, and reveal it if it's hidden
        let current_page = document.location.href.toString().split('#')[0].split('?')[0];
        if (current_page.endsWith('/')) {
            current_page += 'index.html';
        }
        const links = Array.prototype.slice.call(this.querySelectorAll('a'));
        const l = links.length;
        for (let i = 0; i < l; ++i) {
            const link = links[i];
            const href = link.getAttribute('href');
            if (href && !href.startsWith('#') && !/^(?:[a-z+]+:)?\/\//.test(href)) {
                link.href = path_to_root + href;
            }
            // The 'index' page is supposed to alias the first chapter in the book.
            // Check both with and without the '.html' suffix to be robust against pretty URLs
            if (link.href.replace(/\.html$/, '') === current_page.replace(/\.html$/, '')
                || i === 0
                && path_to_root === ''
                && current_page.endsWith('/index.html')) {
                link.classList.add('active');
                let parent = link.parentElement;
                while (parent) {
                    if (parent.tagName === 'LI' && parent.classList.contains('chapter-item')) {
                        parent.classList.add('expanded');
                    }
                    parent = parent.parentElement;
                }
            }
        }
        // Track and set sidebar scroll position
        this.addEventListener('click', e => {
            if (e.target.tagName === 'A') {
                const clientRect = e.target.getBoundingClientRect();
                const sidebarRect = this.getBoundingClientRect();
                sessionStorage.setItem('sidebar-scroll-offset', clientRect.top - sidebarRect.top);
            }
        }, { passive: true });
        const sidebarScrollOffset = sessionStorage.getItem('sidebar-scroll-offset');
        sessionStorage.removeItem('sidebar-scroll-offset');
        if (sidebarScrollOffset !== null) {
            // preserve sidebar scroll position when navigating via links within sidebar
            const activeSection = this.querySelector('.active');
            if (activeSection) {
                const clientRect = activeSection.getBoundingClientRect();
                const sidebarRect = this.getBoundingClientRect();
                const currentOffset = clientRect.top - sidebarRect.top;
                this.scrollTop += currentOffset - parseFloat(sidebarScrollOffset);
            }
        } else {
            // scroll sidebar to current active section when navigating via
            // 'next/previous chapter' buttons
            const activeSection = document.querySelector('#mdbook-sidebar .active');
            if (activeSection) {
                activeSection.scrollIntoView({ block: 'center' });
            }
        }
        // Toggle buttons
        const sidebarAnchorToggles = document.querySelectorAll('.chapter-fold-toggle');
        function toggleSection(ev) {
            ev.currentTarget.parentElement.parentElement.classList.toggle('expanded');
        }
        Array.from(sidebarAnchorToggles).forEach(el => {
            el.addEventListener('click', toggleSection);
        });
    }
}
window.customElements.define('mdbook-sidebar-scrollbox', MDBookSidebarScrollbox);


// ---------------------------------------------------------------------------
// Support for dynamically adding headers to the sidebar.

(function() {
    // This is used to detect which direction the page has scrolled since the
    // last scroll event.
    let lastKnownScrollPosition = 0;
    // This is the threshold in px from the top of the screen where it will
    // consider a header the "current" header when scrolling down.
    const defaultDownThreshold = 150;
    // Same as defaultDownThreshold, except when scrolling up.
    const defaultUpThreshold = 300;
    // The threshold is a virtual horizontal line on the screen where it
    // considers the "current" header to be above the line. The threshold is
    // modified dynamically to handle headers that are near the bottom of the
    // screen, and to slightly offset the behavior when scrolling up vs down.
    let threshold = defaultDownThreshold;
    // This is used to disable updates while scrolling. This is needed when
    // clicking the header in the sidebar, which triggers a scroll event. It
    // is somewhat finicky to detect when the scroll has finished, so this
    // uses a relatively dumb system of disabling scroll updates for a short
    // time after the click.
    let disableScroll = false;
    // Array of header elements on the page.
    let headers;
    // Array of li elements that are initially collapsed headers in the sidebar.
    // I'm not sure why eslint seems to have a false positive here.
    // eslint-disable-next-line prefer-const
    let headerToggles = [];
    // This is a debugging tool for the threshold which you can enable in the console.
    let thresholdDebug = false;

    // Updates the threshold based on the scroll position.
    function updateThreshold() {
        const scrollTop = window.pageYOffset || document.documentElement.scrollTop;
        const windowHeight = window.innerHeight;
        const documentHeight = document.documentElement.scrollHeight;

        // The number of pixels below the viewport, at most documentHeight.
        // This is used to push the threshold down to the bottom of the page
        // as the user scrolls towards the bottom.
        const pixelsBelow = Math.max(0, documentHeight - (scrollTop + windowHeight));
        // The number of pixels above the viewport, at least defaultDownThreshold.
        // Similar to pixelsBelow, this is used to push the threshold back towards
        // the top when reaching the top of the page.
        const pixelsAbove = Math.max(0, defaultDownThreshold - scrollTop);
        // How much the threshold should be offset once it gets close to the
        // bottom of the page.
        const bottomAdd = Math.max(0, windowHeight - pixelsBelow - defaultDownThreshold);
        let adjustedBottomAdd = bottomAdd;

        // Adjusts bottomAdd for a small document. The calculation above
        // assumes the document is at least twice the windowheight in size. If
        // it is less than that, then bottomAdd needs to be shrunk
        // proportional to the difference in size.
        if (documentHeight < windowHeight * 2) {
            const maxPixelsBelow = documentHeight - windowHeight;
            const t = 1 - pixelsBelow / Math.max(1, maxPixelsBelow);
            const clamp = Math.max(0, Math.min(1, t));
            adjustedBottomAdd *= clamp;
        }

        let scrollingDown = true;
        if (scrollTop < lastKnownScrollPosition) {
            scrollingDown = false;
        }

        if (scrollingDown) {
            // When scrolling down, move the threshold up towards the default
            // downwards threshold position. If near the bottom of the page,
            // adjustedBottomAdd will offset the threshold towards the bottom
            // of the page.
            const amountScrolledDown = scrollTop - lastKnownScrollPosition;
            const adjustedDefault = defaultDownThreshold + adjustedBottomAdd;
            threshold = Math.max(adjustedDefault, threshold - amountScrolledDown);
        } else {
            // When scrolling up, move the threshold down towards the default
            // upwards threshold position. If near the bottom of the page,
            // quickly transition the threshold back up where it normally
            // belongs.
            const amountScrolledUp = lastKnownScrollPosition - scrollTop;
            const adjustedDefault = defaultUpThreshold - pixelsAbove
                + Math.max(0, adjustedBottomAdd - defaultDownThreshold);
            threshold = Math.min(adjustedDefault, threshold + amountScrolledUp);
        }

        if (documentHeight <= windowHeight) {
            threshold = 0;
        }

        if (thresholdDebug) {
            const id = 'mdbook-threshold-debug-data';
            let data = document.getElementById(id);
            if (data === null) {
                data = document.createElement('div');
                data.id = id;
                data.style.cssText = `
                    position: fixed;
                    top: 50px;
                    right: 10px;
                    background-color: 0xeeeeee;
                    z-index: 9999;
                    pointer-events: none;
                `;
                document.body.appendChild(data);
            }
            data.innerHTML = `
                <table>
                  <tr><td>documentHeight</td><td>${documentHeight.toFixed(1)}</td></tr>
                  <tr><td>windowHeight</td><td>${windowHeight.toFixed(1)}</td></tr>
                  <tr><td>scrollTop</td><td>${scrollTop.toFixed(1)}</td></tr>
                  <tr><td>pixelsAbove</td><td>${pixelsAbove.toFixed(1)}</td></tr>
                  <tr><td>pixelsBelow</td><td>${pixelsBelow.toFixed(1)}</td></tr>
                  <tr><td>bottomAdd</td><td>${bottomAdd.toFixed(1)}</td></tr>
                  <tr><td>adjustedBottomAdd</td><td>${adjustedBottomAdd.toFixed(1)}</td></tr>
                  <tr><td>scrollingDown</td><td>${scrollingDown}</td></tr>
                  <tr><td>threshold</td><td>${threshold.toFixed(1)}</td></tr>
                </table>
            `;
            drawDebugLine();
        }

        lastKnownScrollPosition = scrollTop;
    }

    function drawDebugLine() {
        if (!document.body) {
            return;
        }
        const id = 'mdbook-threshold-debug-line';
        const existingLine = document.getElementById(id);
        if (existingLine) {
            existingLine.remove();
        }
        const line = document.createElement('div');
        line.id = id;
        line.style.cssText = `
            position: fixed;
            top: ${threshold}px;
            left: 0;
            width: 100vw;
            height: 2px;
            background-color: red;
            z-index: 9999;
            pointer-events: none;
        `;
        document.body.appendChild(line);
    }

    function mdbookEnableThresholdDebug() {
        thresholdDebug = true;
        updateThreshold();
        drawDebugLine();
    }

    window.mdbookEnableThresholdDebug = mdbookEnableThresholdDebug;

    // Updates which headers in the sidebar should be expanded. If the current
    // header is inside a collapsed group, then it, and all its parents should
    // be expanded.
    function updateHeaderExpanded(currentA) {
        // Add expanded to all header-item li ancestors.
        let current = currentA.parentElement;
        while (current) {
            if (current.tagName === 'LI' && current.classList.contains('header-item')) {
                current.classList.add('expanded');
            }
            current = current.parentElement;
        }
    }

    // Updates which header is marked as the "current" header in the sidebar.
    // This is done with a virtual Y threshold, where headers at or below
    // that line will be considered the current one.
    function updateCurrentHeader() {
        if (!headers || !headers.length) {
            return;
        }

        // Reset the classes, which will be rebuilt below.
        const els = document.getElementsByClassName('current-header');
        for (const el of els) {
            el.classList.remove('current-header');
        }
        for (const toggle of headerToggles) {
            toggle.classList.remove('expanded');
        }

        // Find the last header that is above the threshold.
        let lastHeader = null;
        for (const header of headers) {
            const rect = header.getBoundingClientRect();
            if (rect.top <= threshold) {
                lastHeader = header;
            } else {
                break;
            }
        }
        if (lastHeader === null) {
            lastHeader = headers[0];
            const rect = lastHeader.getBoundingClientRect();
            const windowHeight = window.innerHeight;
            if (rect.top >= windowHeight) {
                return;
            }
        }

        // Get the anchor in the summary.
        const href = '#' + lastHeader.id;
        const a = [...document.querySelectorAll('.header-in-summary')]
            .find(element => element.getAttribute('href') === href);
        if (!a) {
            return;
        }

        a.classList.add('current-header');

        updateHeaderExpanded(a);
    }

    // Updates which header is "current" based on the threshold line.
    function reloadCurrentHeader() {
        if (disableScroll) {
            return;
        }
        updateThreshold();
        updateCurrentHeader();
    }


    // When clicking on a header in the sidebar, this adjusts the threshold so
    // that it is located next to the header. This is so that header becomes
    // "current".
    function headerThresholdClick(event) {
        // See disableScroll description why this is done.
        disableScroll = true;
        setTimeout(() => {
            disableScroll = false;
        }, 100);
        // requestAnimationFrame is used to delay the update of the "current"
        // header until after the scroll is done, and the header is in the new
        // position.
        requestAnimationFrame(() => {
            requestAnimationFrame(() => {
                // Closest is needed because if it has child elements like <code>.
                const a = event.target.closest('a');
                const href = a.getAttribute('href');
                const targetId = href.substring(1);
                const targetElement = document.getElementById(targetId);
                if (targetElement) {
                    threshold = targetElement.getBoundingClientRect().bottom;
                    updateCurrentHeader();
                }
            });
        });
    }

    // Takes the nodes from the given head and copies them over to the
    // destination, along with some filtering.
    function filterHeader(source, dest) {
        const clone = source.cloneNode(true);
        clone.querySelectorAll('mark').forEach(mark => {
            mark.replaceWith(...mark.childNodes);
        });
        dest.append(...clone.childNodes);
    }

    // Scans page for headers and adds them to the sidebar.
    document.addEventListener('DOMContentLoaded', function() {
        const activeSection = document.querySelector('#mdbook-sidebar .active');
        if (activeSection === null) {
            return;
        }

        const main = document.getElementsByTagName('main')[0];
        headers = Array.from(main.querySelectorAll('h2, h3, h4, h5, h6'))
            .filter(h => h.id !== '' && h.children.length && h.children[0].tagName === 'A');

        if (headers.length === 0) {
            return;
        }

        // Build a tree of headers in the sidebar.

        const stack = [];

        const firstLevel = parseInt(headers[0].tagName.charAt(1));
        for (let i = 1; i < firstLevel; i++) {
            const ol = document.createElement('ol');
            ol.classList.add('section');
            if (stack.length > 0) {
                stack[stack.length - 1].ol.appendChild(ol);
            }
            stack.push({level: i + 1, ol: ol});
        }

        // The level where it will start folding deeply nested headers.
        const foldLevel = 3;

        for (let i = 0; i < headers.length; i++) {
            const header = headers[i];
            const level = parseInt(header.tagName.charAt(1));

            const currentLevel = stack[stack.length - 1].level;
            if (level > currentLevel) {
                // Begin nesting to this level.
                for (let nextLevel = currentLevel + 1; nextLevel <= level; nextLevel++) {
                    const ol = document.createElement('ol');
                    ol.classList.add('section');
                    const last = stack[stack.length - 1];
                    const lastChild = last.ol.lastChild;
                    // Handle the case where jumping more than one nesting
                    // level, which doesn't have a list item to place this new
                    // list inside of.
                    if (lastChild) {
                        lastChild.appendChild(ol);
                    } else {
                        last.ol.appendChild(ol);
                    }
                    stack.push({level: nextLevel, ol: ol});
                }
            } else if (level < currentLevel) {
                while (stack.length > 1 && stack[stack.length - 1].level > level) {
                    stack.pop();
                }
            }

            const li = document.createElement('li');
            li.classList.add('header-item');
            li.classList.add('expanded');
            if (level < foldLevel) {
                li.classList.add('expanded');
            }
            const span = document.createElement('span');
            span.classList.add('chapter-link-wrapper');
            const a = document.createElement('a');
            span.appendChild(a);
            a.href = '#' + header.id;
            a.classList.add('header-in-summary');
            filterHeader(header.children[0], a);
            a.addEventListener('click', headerThresholdClick);
            const nextHeader = headers[i + 1];
            if (nextHeader !== undefined) {
                const nextLevel = parseInt(nextHeader.tagName.charAt(1));
                if (nextLevel > level && level >= foldLevel) {
                    const toggle = document.createElement('a');
                    toggle.classList.add('chapter-fold-toggle');
                    toggle.classList.add('header-toggle');
                    toggle.addEventListener('click', () => {
                        li.classList.toggle('expanded');
                    });
                    const toggleDiv = document.createElement('div');
                    toggleDiv.textContent = '❱';
                    toggle.appendChild(toggleDiv);
                    span.appendChild(toggle);
                    headerToggles.push(li);
                }
            }
            li.appendChild(span);

            const currentParent = stack[stack.length - 1];
            currentParent.ol.appendChild(li);
        }

        const onThisPage = document.createElement('div');
        onThisPage.classList.add('on-this-page');
        onThisPage.append(stack[0].ol);
        const activeItemSpan = activeSection.parentElement;
        activeItemSpan.after(onThisPage);
    });

    document.addEventListener('DOMContentLoaded', reloadCurrentHeader);
    document.addEventListener('scroll', reloadCurrentHeader, { passive: true });
})();

