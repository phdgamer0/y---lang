// y-- syntax colours for the book: registers a `ymm` language with mdBook's highlight.js (10.x)
(function () {
	if (!window.hljs) return;
	hljs.registerLanguage('ymm', function (hljs) {
		var KEYWORDS = {
			keyword: 'let define function return if elif else for while do then break continue skip delete and or not xor ' +
				'nand nor nxor cached lambda omit is in const try catch throw finally assert switch case default import ' +
				'from as class inherits spawn detached select when after extern struct has errno retained packed align',
			literal: 'true false None NoType',
			// the functions registered in src/stdlib/builtins.cpp
			built_in: 'int float str string bool object list dict set tuple vector bigint pair self super print println input range length ' +
				'typeof max min sum swap exit isConst isLocked yield sleep current_task eprint eprintln abs round clamp divmod all any chr ord enumerate repr reversed sorted ' +
				'int8 int16 int32 int64 uint8 uint16 uint32 uint64 byte float32 float64 bytes any stack_array span bitset ordered_map ptr owned_str callback ' +
				'c_char c_uchar c_short c_ushort c_int c_uint c_long c_ulong c_longlong c_ulonglong c_size c_ssize c_wchar c_float c_double'
		};
		var NUMBER = { className: 'number', begin: '\\b(0[xX][0-9a-fA-F_]+|0[bB][01_]+|0[oO][0-7_]+|\\d[\\d_]*(\\.\\d[\\d_]*)?([eE][+-]?\\d+)?([iu](8|16|32|64)|f(32|64))?)\\b', relevance: 0 };
		var SUBST = { className: 'subst', begin: '\\{', end: '\\}', keywords: KEYWORDS, contains: [] };
		var STRING = { className: 'string', variants: [{ begin: '"', end: '"' }, { begin: "'", end: "'" }], contains: [hljs.BACKSLASH_ESCAPE] };
		var FSTRING = { className: 'string', variants: [{ begin: '[fF]"', end: '"' }, { begin: "[fF]'", end: "'" }], contains: [hljs.BACKSLASH_ESCAPE, SUBST] };
		SUBST.contains = [STRING, NUMBER];
		return {
			name: 'y--',
			keywords: KEYWORDS,
			contains: [
				hljs.COMMENT('~', '$'),
				hljs.COMMENT('`', '`'),
				{ className: 'meta', begin: '#(public|private|protected):' },
				{ className: 'meta', begin: '^\\s*#(module|constraint)\\b' },
				// `let weak self.x` / `let acyclic obj.x`: modifiers only there; `let weak = 3` and `weak + 1` stay names
				{ className: 'keyword', begin: '\\blet\\s+(const\\s+)?(weak|acyclic)(?=\\s+(self|obj)\\s*\\.)' },
				// named argument `f(%name = value)`: the % counts at the start of an argument; `a %b` and `a % b` are modulo
				{ className: 'params', begin: '(?<=(?:^|[(,])[ \\t]*)%[A-Za-z_]\\w*(?=\\s*=(?!=))' },
				// `define type Name[P] = ...`: `type` is a keyword only there (`let type = 1` stays a name), the name is a title
				{ className: 'keyword', begin: '\\bdefine\\s+type(?=\\s+[A-Za-z_]\\w*\\s*[=\\[])' },
				{ className: 'title', begin: '(?<=\\bdefine\\s+type\\s+)[A-Za-z_]\\w*(?=\\s*[=\\[])' },
				{ className: 'keyword', begin: '\\bat(?=\\s+(low|normal|high)\\b)' },
				{ className: 'built_in', begin: '\\b(Channel|Mutex|RwLock|Atomic|Task|Thread|Process|Hash|Encoding|Csv|Json|Itertools|Collections|Ffi|Socket|Types|Deque|DefaultDict|OrderedMap|CappedList|BitSet|FixedArray|Date|DateTime|TimeDelta|Generator)\\b' },
				{ className: 'meta', begin: '^\\s*#mode\\s*=\\s*(strict|dynamic)\\b' },
				FSTRING, STRING, NUMBER,
				{ className: 'function', beginKeywords: 'function', end: '[(:]', excludeEnd: true, contains: [{ className: 'title', begin: '[A-Za-z_]\\w*' }] },
				{ className: 'class', beginKeywords: 'class', end: '[:{]', excludeEnd: true, keywords: 'class inherits', contains: [{ className: 'title', begin: '\\b(?!inherits\\b)[A-Za-z_]\\w*' }] },
				{ className: 'title', begin: '\\b__\\w+__\\b' },
				{ className: 'type', begin: '\\b[A-Z]\\w*Error\\b' }
			]
		};
	});
	var blocks = document.querySelectorAll('code.language-ymm');
	for (var i = 0; i < blocks.length; i++) {
		blocks[i].textContent = blocks[i].textContent; // drop spans from the first, language-less pass
		blocks[i].classList.remove('hljs');
		hljs.highlightBlock(blocks[i]);
	}
})();
