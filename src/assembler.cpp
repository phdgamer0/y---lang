#include "ylang/int128.hpp"
#include "ylang/assembler.hpp"
#include "ylang/fixed.hpp"

// Mnemonics are the opcode names without "OP_", so every opcode has a unique one.
std::string opToMnemonic(OpCode op) {
	return OpCodeToString(op).substr(3);
}

OpCode mnemonicToOp(const std::string &mn) {
	static const std::unordered_map<std::string, OpCode> table = [] {
		std::unordered_map<std::string, OpCode> t;
		for (int i = 0; i <= (int)OpCode::OP_BUILD_LIST_CONST; i++)
			t[opToMnemonic((OpCode)i)] = (OpCode)i;
		for (int i = (int)OpCode::OP_JUMP_SET_OR; i <= (int)OpCode::OP_REF_INDEX_ARG; i++)
			t[opToMnemonic((OpCode)i)] = (OpCode)i;
		return t;
	}();
	auto it = table.find(mn);
	if (it == table.end())
		throw std::runtime_error("unknown instruction '" + mn + "' in .yb file");
	return it->second;
}

// Number of operand bytes after the opcode at code[i]. Must match how VM::run decodes each instruction.
size_t operandBytes(const std::vector<uint8_t> &code, size_t i) {
	auto at = [&](size_t k) -> size_t { return k < code.size() ? code[k] : 0; };
	switch ((OpCode)code[i]) {
	case OpCode::OP_BUILD_DICT:
	case OpCode::OP_BUILD_FSTRING:
	case OpCode::OP_BUILD_LIST:
	case OpCode::OP_BUILD_RANGE:
	case OpCode::OP_BUILD_SET:
	case OpCode::OP_BUILD_TUPLE:
	case OpCode::OP_BUILD_VECTOR:
	case OpCode::OP_CALL:
	case OpCode::OP_CLASS:
	case OpCode::OP_CONSTANT:
	case OpCode::OP_DEBUG_NAME:
	case OpCode::OP_DICT_SET:
	case OpCode::OP_GET_LOCAL:
	case OpCode::OP_GET_PROPERTY:
	case OpCode::OP_GET_VAR:
	case OpCode::OP_IMPORT:
	case OpCode::OP_INC_LOCAL:
	case OpCode::OP_INCDEC:
	case OpCode::OP_UNPACK_N:
	case OpCode::OP_UNPACK_STREAMS:
	case OpCode::OP_POP_UNDER:
	case OpCode::OP_SPREAD_ARG:
	case OpCode::OP_SPREAD_EXPAND:
	case OpCode::OP_LIST_APPEND:
	case OpCode::OP_METHOD:
	case OpCode::OP_REF_LOCAL:
	case OpCode::OP_REF_PROPERTY:
	case OpCode::OP_REF_VAR:
	case OpCode::OP_SET_ADD:
	case OpCode::OP_SET_FLAGS:
	case OpCode::OP_SET_LOCAL:
	case OpCode::OP_SET_LOCAL_POP:
	case OpCode::OP_SET_VAR:
	case OpCode::OP_SKIP_ITER:
	case OpCode::OP_SHIELD_END:
		return 1;
	case OpCode::OP_CLASS_FIELD:
	case OpCode::OP_CONSTANT_LONG:
	case OpCode::OP_DEFINE_VAR:
	case OpCode::OP_INC_INDEX:
	case OpCode::OP_INVOKE:
	case OpCode::OP_JUMP:
	case OpCode::OP_JUMP_IF_FALSE:
	case OpCode::OP_JUMP_IF_NOT_OBJECT:
	case OpCode::OP_JUMP_SET_OR:
	case OpCode::OP_JUMP_SET_AND:
	case OpCode::OP_LOOP:
	case OpCode::OP_SET_PROPERTY:
	case OpCode::OP_CHECK_TYPE:
	case OpCode::OP_ARITH_LOCAL:
	case OpCode::OP_POP_JUMP_IF_FALSE:
	case OpCode::OP_BUILD_LIST_CONST:
		return 2;
	case OpCode::OP_INC_PROPERTY:
	case OpCode::OP_IS_IN_CONST:
		return 3;
	case OpCode::OP_FOR_ITER: // jump(2) count refMask constMask
		return 5;
	case OpCode::OP_JUMP_IF_NOT_LT:
	case OpCode::OP_TRY_ENTER:
		return 4;
	case OpCode::OP_WIDE: // hi, the instruction, and that instruction's own operands
		return i + 2 < code.size() ? 2 + operandBytes(code, i + 2) : 2;
	case OpCode::OP_CATCH: // count, then one constant index per caught type
		return 1 + at(i + 1);
	case OpCode::OP_SWITCH_TABLE: // min constant, count, then a 2-byte offset per entry
		return 2 + 2 * at(i + 2);
	case OpCode::OP_DEFINE_REF: // name, sub-op, and a target name only for variable refs
	case OpCode::OP_SET_REF:
		return 2 + ((OpCode)at(i + 2) == OpCode::OP_REF_VAR ? 1 : (OpCode)at(i + 2) == OpCode::OP_WIDE ? 3 : 0); // a wide target: WIDE hi REF_VAR lo
	default:
		return 0;
	}
}

std::string escapeString(const std::string &s) {
	std::string r;
	for (char c : s) {
		if (c == '\n')
			r += "\\n";
		else if (c == '\r')
			r += "\\r";
		else if (c == '\t')
			r += "\\t";
		else if (c == '\\')
			r += "\\\\";
		else if (c == '\"')
			r += "\\\"";
		else
			r += c;
	}
	return r;
}

std::string unescapeString(const std::string &s) {
	std::string r;
	for (size_t i = 0; i < s.length(); i++) {
		if (s[i] == '\\' && i + 1 < s.length()) {
			char n = s[i + 1];
			if (n == 'n')
				r += '\n';
			else if (n == 'r')
				r += '\r';
			else if (n == 't')
				r += '\t';
			else if (n == '\\')
				r += '\\';
			else if (n == '"')
				r += '"';
			else
				throw std::runtime_error(std::string("bad escape '\\") + n + "' in a string of the .yb file");
			i++;
		} else {
			r += s[i];
		}
	}
	return r;
}

int AssemblyState::getId(FunctionObject *f) {
		if (funcToId.find(f) == funcToId.end()) {
			int id = (int)funcs.size();
			funcs.push_back(f);
			funcToId[f] = id;

			if (f->chunk)
				collect(f->chunk);
			for (auto &p : f->params)
				if (p.defaultChunk)
					collect(p.defaultChunk);
			for (auto *rc : f->defaultRetChunks)
				if (rc)
					collect(rc);
		}
		return funcToId[f];
	}

void AssemblyState::collect(Chunk *c) {
		for (const Value &v : c->constants) {
			if (v.type == ValueType::FUNCTION && v.ref) {
				getId(static_cast<FunctionObject *>(v.ref.get()));
			}
		}
	}

static void writeConst(std::ostream &os, const Value &v, AssemblyState &state) {
	auto seq = [&](const char *tag, const std::vector<Value> &el) {
		os << tag << " " << el.size();
		for (const auto &e : el) {
			os << " ";
			writeConst(os, e, state);
		}
	};
	switch (v.type) {
	case ValueType::INT:
		os << ((v.fw & 0x40) ? "LINT " : "INT ") << v.iVal; // LINT: a literal operand
		break;
	case ValueType::FIXED:
		if (fwIsFloat(fwKind(v))) {
			char buf[40];
			if (std::isfinite(v.fVal))
				std::snprintf(buf, sizeof buf, "%.17g", v.fVal);
			else
				std::snprintf(buf, sizeof buf, "%s", std::isnan(v.fVal) ? "nan" : (v.fVal > 0 ? "inf" : "-inf"));
			os << "FIXED " << fwName(fwKind(v)) << " " << buf;
		} else
			os << "FIXED " << fwName(fwKind(v)) << " " << fwI128ToString(fixedInt(v));
		break;
	case ValueType::FLOAT:
		if (std::isfinite(v.fVal)) {
			char buf[40];
			std::snprintf(buf, sizeof buf, "%.17g", v.fVal); // exact round trip
			os << ((v.fw & 0x40) ? "LFLOAT " : "FLOAT ") << buf;
		} else
			os << ((v.fw & 0x40) ? "LFLOAT " : "FLOAT ") << (std::isnan(v.fVal) ? "nan" : (v.fVal > 0 ? "inf" : "-inf"));
		break;
	case ValueType::BOOL:
		os << "BOOL " << (v.bVal ? "true" : "false");
		break;
	case ValueType::STRING:
		os << "STR \"" << escapeString(v.asString()) << "\"";
		break;
	case ValueType::BYTES: { // BYTES x<hex> ("x" alone is empty)
		auto &d = static_cast<BytesObject *>(v.ref.get())->data;
		static const char *hx = "0123456789abcdef";
		os << "BYTES x";
		for (uint8_t b : d)
			os << hx[b >> 4] << hx[b & 15];
		break;
	}
	case ValueType::BIGINT:
		os << "BIG " << bigIntToString(static_cast<BigIntObject *>(v.ref.get()));
		break;
	case ValueType::NONE:
		os << "NONE";
		break;
	case ValueType::NOTYPE:
		os << "NOTY";
		break;
	case ValueType::OMIT_MARKER:
		os << "OMIT";
		break;
	case ValueType::FUNCTION:
		os << "FUNC " << state.getId(static_cast<FunctionObject *>(v.ref.get()));
		break;
	case ValueType::LIST:
		seq("LIST", static_cast<ListObject *>(v.ref.get())->elements);
		break;
	case ValueType::TUPLE:
		seq("TUPLE", static_cast<TupleObject *>(v.ref.get())->elements);
		break;
	case ValueType::VECTOR:
		seq("VEC", static_cast<VectorObject *>(v.ref.get())->elements);
		break;
	case ValueType::SET: {
		auto &el = static_cast<SetObject *>(v.ref.get())->elements;
		seq("SET", std::vector<Value>(el.begin(), el.end()));
		break;
	}
	case ValueType::DICT: {
		std::vector<Value> flat;
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items) {
			flat.push_back(kv.first);
			flat.push_back(kv.second);
		}
		seq("DICT", flat);
		break;
	}
	default:
		throw std::runtime_error("cannot write a constant of type " + std::to_string((int)v.type) + " to .yb");
	}
}

void saveChunkAssembly(Chunk *chunk, std::ostream &os, AssemblyState &state, std::string indent) {
	if (!chunk) {
		os << indent << ".nullchunk\n";
		return;
	}
	for (const auto &spec : chunk->typeSpecs) // OP_CHECK_TYPE operands, in order
		os << indent << ".typespec " << spec->storeText() << "\n";
	for (const auto &nm : chunk->captureNames) // a closure template: its capture names (TransferError texts)
		os << indent << ".capture " << nm << "\n";
	os << indent << ".const\n";
	for (size_t i = 0; i < chunk->constants.size(); i++) {
		os << indent << i << " : ";
		writeConst(os, chunk->constants[i], state);
		os << "\n";
	}
	// one instruction per line: address, mnemonic, raw operand bytes, @source-line, ; note
	os << indent << ".code\n";
	const auto &code = chunk->code;
	for (size_t i = 0; i < code.size();) {
		OpCode op = static_cast<OpCode>(code[i]);
		size_t n = operandBytes(code, i);
		os << indent << std::right << std::setw(4) << std::setfill('0') << i << std::setfill(' ') << "  " << opToMnemonic(op);
		for (size_t k = 1; k <= n && i + k < code.size(); k++)
			os << " " << (int)code[i + k];
		if (i < chunk->lines.size()) {
			os << " @" << chunk->lines[i];
			if (i < chunk->columns.size() && chunk->columns[i] > 0)
				os << ":" << chunk->columns[i]; // @line:col, so errors from .yb point at the same column
		}
		if (n >= 2 && (op == OpCode::OP_JUMP || op == OpCode::OP_JUMP_IF_FALSE || op == OpCode::OP_JUMP_IF_NOT_OBJECT || op == OpCode::OP_JUMP_SET_OR || op == OpCode::OP_JUMP_SET_AND || op == OpCode::OP_POP_JUMP_IF_FALSE || op == OpCode::OP_LOOP)) {
			size_t off = (code[i + 1] << 8) | code[i + 2];
			os << "  ; -> " << (op == OpCode::OP_LOOP ? i + 3 - off : i + 3 + off);
		} else if (n >= 1 && (op == OpCode::OP_CONSTANT || op == OpCode::OP_GET_VAR || op == OpCode::OP_SET_VAR || op == OpCode::OP_DEFINE_VAR ||
										op == OpCode::OP_GET_PROPERTY || op == OpCode::OP_SET_PROPERTY || op == OpCode::OP_INVOKE || op == OpCode::OP_IMPORT)) {
			size_t k = code[i + 1];
			if (k < chunk->constants.size() && chunk->constants[k].type == ValueType::STRING)
				os << "  ; " << escapeString(chunk->constants[k].asString());
		}
		os << "\n";
		i += 1 + n;
	}
	os << indent << ".endchunk\n";
}

void saveAssembly(Chunk *mainChunk, std::ostream &os, const CompiledSource *src) {
	AssemblyState state;
	state.collect(mainChunk);

	os << "; Generated by y--lang Assembler\n";
	os << ".version " << ymcVersionFor(src && (src->strict || src->release || src->module)) << "\n";
	if (src && src->strict)
		os << ".mode strict\n";
	if (src && src->release)
		os << ".release\n";
	if (src && src->module)
		os << ".module\n";
	if (src && !src->path.empty())
		os << ".source \"" << escapeString(src->path) << "\" " << src->size << " " << src->hash << "\n";
	os << "\n";
	for (size_t i = 0; i < state.funcs.size(); i++) {
		FunctionObject *f = state.funcs[i];
		os << ".function " << i << "\n";
		os << "  .name \"" << escapeString(f->name) << "\"\n";
		os << "  .params " << f->params.size() << "\n";
		for (auto &p : f->params) {
			os << "    \"" << escapeString(p.name) << "\" " << (int)p.mode << " " << (int)p.type << " " << (int)p.isConst + 2 * (int)p.readOnly << " " << p.isVariadic << " " << p.isKwargs << "\n";
			if (p.spec)
				os << "    .type " << p.spec->storeText() << "\n";
			os << "    .default\n";
			saveChunkAssembly(p.defaultChunk, os, state, "      ");
		}
		os << "  .returnType " << (int)f->returnType << "\n";
		if (f->returnSpec)
			os << "  .returnSpec " << f->returnSpec->storeText() << "\n";
		os << "  .returnsConst " << f->returnsConst << "\n";
		os << "  .isCached " << f->isCached << "\n";
		os << "  .returnsRef " << f->returnsRef << "\n";
		if (f->usesSelf)
			os << "  .usesSelf 1\n";
		if (f->captureSlots)
			os << "  .captures " << f->captureSlots << "\n";
		os << "  .retChunks " << f->defaultRetChunks.size() << "\n";
		for (auto *rc : f->defaultRetChunks) {
			os << "    .retchunk\n";
			saveChunkAssembly(rc, os, state, "      ");
		}
		os << "  .body\n";
		saveChunkAssembly(f->chunk, os, state, "    ");
		os << "\n";
	}

	os << ".main\n";
	saveChunkAssembly(mainChunk, os, state, "  ");
}

// Drops a trailing "; comment" but keeps ';' that are inside string literals.
static std::string stripComment(const std::string &line) {
	bool inStr = false;
	for (size_t i = 0; i < line.size(); i++) {
		if (inStr && line[i] == '\\')
			i++;
		else if (line[i] == '"')
			inStr = !inStr;
		else if (!inStr && line[i] == ';')
			return line.substr(0, i);
	}
	return line;
}

static std::string trim(std::string line) {
	line.erase(0, line.find_first_not_of(" \t\r\n"));
	line.erase(line.find_last_not_of(" \t\r\n") + 1);
	return line;
}

// Splits on spaces; a "quoted string" (with escapes) is one token, returned unescaped and marked by a leading '"'.
static std::vector<std::string> tokens(const std::string &s) {
	std::vector<std::string> out;
	for (size_t i = 0; i < s.size();) {
		if (isspace((unsigned char)s[i])) {
			i++;
		} else if (s[i] == '"') {
			std::string raw;
			for (i++; i < s.size() && s[i] != '"'; i++) {
				if (s[i] == '\\' && i + 1 < s.size())
					raw += s[i++];
				raw += s[i];
			}
			if (i >= s.size())
				throw std::runtime_error("unterminated string constant in .yb file: " + s);
			i++;
			out.push_back("\"" + unescapeString(raw));
		} else {
			size_t j = s.find_first_of(" \t", i);
			if (j == std::string::npos)
				j = s.size();
			out.push_back(s.substr(i, j - i));
			i = j;
		}
	}
	return out;
}

// a bad type spec is a file problem, not a program syntax error
static std::shared_ptr<TypeSpec> parseSpecLine(const std::string &text) {
	try {
		return parseTypeSpecText(text);
	} catch (const LangError &) {
		throw std::runtime_error("bad type spec '" + text + "' in .yb file");
	}
}

static Value readConst(const std::vector<std::string> &t, size_t &k, std::map<int, FunctionObject *> &funcs) {
	if (k >= t.size())
		throw std::runtime_error("truncated constant in .yb file");
	static int depth = 0; // same limit as the .ymc loader: a hand-made file must not overflow the C stack
	struct Depth {
		Depth() {
			if (++depth > 200) {
				depth = 0;
				throw std::runtime_error("corrupt bytecode: constants nested too deeply");
			}
		}
		~Depth() { if (depth > 0) --depth; }
	} depthGuard;
	const std::string tag = t[k++];
	auto next = [&]() -> const std::string & {
		if (k >= t.size())
			throw std::runtime_error("truncated constant in .yb file");
		return t[k++];
	};
	auto seq = [&]() {
		size_t n = std::stoul(next());
		std::vector<Value> el;
		el.reserve(n);
		for (size_t i = 0; i < n; i++)
			el.push_back(readConst(t, k, funcs));
		return el;
	};
	if (tag == "INT" || tag == "LINT") {
		const std::string &s = next();
		size_t used = 0;
		long long n = std::stoll(s, &used);
		if (used != s.size())
			throw std::runtime_error("bad INT constant '" + s + "' in .yb file");
		Value iv = Value::Int(n);
		if (tag == "LINT")
			iv.fw = 0x40; // a literal operand
		return iv;
	}
	if (tag == "FIXED") { // FIXED uint8 255 / FIXED float32 1.5
		const std::string kindName = next();
		uint8_t fk = fwFromName(kindName);
		const std::string &s = next();
		if (fk == FW_NONE)
			throw std::runtime_error("bad FIXED constant kind '" + kindName + "' in .yb file");
		char *end = nullptr;
		if (fwIsFloat(fk)) {
			double d = std::strtod(s.c_str(), &end);
			if (s.empty() || *end)
				throw std::runtime_error("bad FIXED constant '" + s + "' in .yb file");
			return Value::FixedFloat(fk, d);
		}
		if (s.empty() || s.size() > 30 || s.find_first_not_of("-0123456789") != std::string::npos)
			throw std::runtime_error("bad FIXED constant '" + s + "' in .yb file");
		y_i128 n = 0;
		for (size_t i = s[0] == '-'; i < s.size(); i++)
			n = n * 10 + (s[i] - '0');
		if (s[0] == '-')
			n = -n;
		if (!fwFits(fk, n))
			throw std::runtime_error("FIXED constant '" + s + "' does not fit " + kindName + " in .yb file");
		return Value::Fixed(fk, (long long)(unsigned long long)n);
	}
	if (tag == "FLOAT" || tag == "LFLOAT") {
		const std::string &s = next();
		char *end = nullptr;
		double d = std::strtod(s.c_str(), &end);
		if (s.empty() || *end)
			throw std::runtime_error("bad FLOAT constant '" + s + "' in .yb file");
		if (std::isinf(d) && s.find_first_of("iI") == std::string::npos) // a source literal that overflows is an error too
			throw std::runtime_error("FLOAT constant '" + s + "' is out of range in .yb file");
		Value fv = Value::Float(d);
		if (tag == "LFLOAT")
			fv.fw = 0x40;
		return fv;
	}
	if (tag == "BOOL") {
		const std::string &s = next();
		if (s != "true" && s != "false")
			throw std::runtime_error("bad BOOL constant '" + s + "' in .yb file (use true or false)");
		return Value::Bool(s == "true");
	}
	if (tag == "STR") {
		const std::string &s = next();
		if (s.empty() || s[0] != '"')
			throw std::runtime_error("a STR constant in a .yb file needs a quoted string, got " + s);
		return Value::String(s.substr(1));
	}
	if (tag == "BYTES") {
		const std::string &s = next();
		if (s.empty() || s[0] != 'x' || (s.size() - 1) % 2)
			throw std::runtime_error("bad BYTES constant '" + s + "' in .yb file (x followed by pairs of hex digits)");
		std::vector<uint8_t> d;
		for (size_t q = 1; q < s.size(); q += 2) {
			if (!isxdigit((unsigned char)s[q]) || !isxdigit((unsigned char)s[q + 1]))
				throw std::runtime_error("bad BYTES constant '" + s + "' in .yb file");
			d.push_back((uint8_t)std::stoi(s.substr(q, 2), nullptr, 16));
		}
		return Value::Bytes(std::move(d));
	}
	if (tag == "BIG")
		return Value::BigInt(next());
	if (tag == "NONE")
		return Value::None();
	if (tag == "NOTY")
		return Value::NoType();
	if (tag == "OMIT") {
		Value v;
		v.type = ValueType::OMIT_MARKER;
		return v;
	}
	if (tag == "FUNC") {
		int id = std::stoi(next());
		if (!funcs.count(id))
			throw std::runtime_error("unknown function id " + std::to_string(id) + " in .yb file");
		Value v;
		v.type = ValueType::FUNCTION;
		// one owner per function: a file that names the same function twice must not free it twice
		static auto &owners = *new std::map<HeapObject *, std::weak_ptr<HeapObject>>; // never destroyed: runs after the heap is gone
		auto &w = owners[funcs[id]];
		v.ref = w.lock();
		if (!v.ref)
			w = v.ref = std::shared_ptr<HeapObject>(funcs[id]);
		return v;
	}
	if (tag == "LIST")
		return Value::List(seq());
	if (tag == "TUPLE")
		return Value::Tuple(seq());
	if (tag == "VEC")
		return Value::Vector(seq());
	if (tag == "SET") {
		auto el = seq();
		return Value::Set(ValueSet(el.begin(), el.end())); // insertion order = as written, like a literal
	}
	if (tag == "DICT") {
		auto flat = seq();
		ValueMap m;
		// as written, like a literal: a repeated key keeps its first position and takes the last value
		for (size_t i = 0; i + 1 < flat.size(); i += 2)
			m[flat[i]] = flat[i + 1];
		return Value::Dict(m);
	}
	throw std::runtime_error("unknown constant type '" + tag + "' in .yb file");
}

Chunk *loadChunkAssembly(std::istream &is, std::map<int, FunctionObject *> &funcs) {
	Chunk *chunk = new Chunk();
	std::string line;
	bool inConst = false, inCode = false;

	while (std::getline(is, line)) {
		line = trim(stripComment(line));
		if (line.empty())
			continue;
		if (line == ".nullchunk") {
			bool started = inConst || inCode || !chunk->typeSpecs.empty();
			delete chunk;
			if (started) // only a whole chunk can be absent; the rest of this one would be read as something else
				throw std::runtime_error("corrupt .yb file: '.nullchunk' inside a chunk");
			return nullptr;
		}
		if (line == ".endchunk")
			break;
		if (line.rfind(".capture ", 0) == 0) {
			chunk->captureNames.push_back(trim(line.substr(9)));
			continue;
		}
		if (line.rfind(".typespec ", 0) == 0) {
			chunk->typeSpecs.push_back(parseSpecLine(line.substr(10)));
			continue;
		}
		if (line == ".const" || line == ".code") {
			inConst = line == ".const";
			inCode = !inConst;
			continue;
		}
		if (inConst) {
			size_t colon = line.find(':');
			if (colon == std::string::npos)
				throw std::runtime_error("bad constant line in .yb file (needs 'index : value'): " + line);
			if (trim(line.substr(0, colon)) != std::to_string(chunk->constants.size()))
				throw std::runtime_error("constant label '" + trim(line.substr(0, colon)) + "' should be " + std::to_string(chunk->constants.size()) + " in .yb file: " + line);
			auto t = tokens(line.substr(colon + 1));
			size_t k = 0;
			chunk->constants.push_back(readConst(t, k, funcs));
			if (k != t.size())
				throw std::runtime_error("extra text after the constant in .yb file: " + line);
			Chunk::markLiteral(chunk->constants.back());
		} else if (inCode) {
			// "addr MNEMONIC b1 b2 ... @line": every number after the mnemonic is one operand byte
			auto t = tokens(line);
			if (t.size() < 2)
				throw std::runtime_error("bad instruction line in .yb file: " + line);
			int srcLine = 0, srcCol = 0;
			std::vector<uint8_t> bytes = {static_cast<uint8_t>(mnemonicToOp(t[1]))};
			for (size_t k = 2; k < t.size(); k++) {
				if (t[k][0] == '@') {
					size_t colon = t[k].find(':');
					srcLine = std::stoi(t[k].substr(1));
					if (colon != std::string::npos)
						srcCol = std::stoi(t[k].substr(colon + 1));
					continue;
				}
				int b = std::stoi(t[k]);
				if (b < 0 || b > 255)
					throw std::runtime_error("operand out of byte range in .yb file: " + line);
				bytes.push_back((uint8_t)b);
			}
			// one instruction per line: a missing or extra operand would shift every instruction after it
			if (operandBytes(bytes, 0) != bytes.size() - 1)
				throw std::runtime_error("wrong number of operands in .yb file: " + line);
			for (uint8_t b : bytes)
				chunk->write(b, srcLine, srcCol);
		}
	}
	return chunk;
}

Chunk *loadAssembly(std::istream &is, CompiledSource *src) {
	std::map<int, FunctionObject *> funcs;
	std::string line;

	// header: ".version N" must come first (comments and blank lines aside), then an optional ".source"
	bool sawVersion = false;
	std::streampos bodyStart = is.tellg();
	while (std::getline(is, line)) {
		std::string t = trim(stripComment(line));
		if (t.empty()) {
			bodyStart = is.tellg();
			continue;
		}
		if (t.rfind(".version", 0) == 0 && sawVersion)
			throw std::runtime_error("corrupt .yb file: more than one '.version' line");
		if (t.rfind(".version", 0) == 0 && !sawVersion) {
			long long v = -1;
			std::string vtext = trim(t.substr(8));
			std::stringstream vs(vtext);
			bool parsed = (vs >> v) && vs.peek() == EOF;
			if (!parsed || v < 0 || !ymcVersionKnown((uint64_t)v))
				throw std::runtime_error("assembly format version " + (parsed ? std::to_string(v) : "'" + vtext + "'") + " is not supported (this ymm reads versions " + std::to_string(YMC_FORMAT_VERSION) + " to " + std::to_string(YMC_FORMAT_VERSION_FLAGS_WIDE) + "): recompile from the .ymm source");
			sawVersion = true;
			bodyStart = is.tellg();
			continue;
		}
		if (sawVersion && t == ".release") { // a build without overflow checks (`-c --release`)
			if (src)
				src->release = true;
			bodyStart = is.tellg();
			continue;
		}
		if (sawVersion && t == ".module") { // made from a `#module` file
			if (src)
				src->module = true;
			bodyStart = is.tellg();
			continue;
		}
		if (sawVersion && t.rfind(".mode", 0) == 0) {
			if (trim(t.substr(5)) != "strict")
				throw std::runtime_error("unknown mode '" + trim(t.substr(5)) + "' in the '.mode' line");
			if (src)
				src->strict = true;
			bodyStart = is.tellg();
			continue;
		}
		if (sawVersion && t.rfind(".source", 0) == 0) {
			auto tk = tokens(t.substr(7));
			if (src && tk.size() >= 3) {
				src->path = tk[0].substr(1);
				src->size = std::stoull(tk[1]);
				src->hash = std::stoull(tk[2]);
			}
			bodyStart = is.tellg();
			continue;
		}
		break;
	}
	if (!sawVersion)
		throw std::runtime_error("missing '.version' line: this is not a ymm assembly file, or it was made by an older ymm; recompile it from the .ymm source with `ymm -c -h`");
	is.clear();
	is.seekg(bodyStart);

	// First pass: create empty functions so references resolve correctly
	std::streampos startPos = is.tellg();
	while (std::getline(is, line)) {
		line.erase(0, line.find_first_not_of(" \t\r\n"));
		if (line.substr(0, 9) == ".function") {
			int id = 0;
			std::stringstream ss(line.substr(9));
			if (!(ss >> id) || funcs.count(id))
				throw std::runtime_error("bad or repeated function id in line: " + line);
			funcs[id] = new FunctionObject(std::vector<ParamSpec>(), ValueType::NOTYPE, std::vector<Expr *>(), false, std::vector<Stmt *>(), nullptr, false, nullptr);
		}
	}
	is.clear();
	is.seekg(startPos);

	// Second pass: parse everything
	Chunk *mainChunk = nullptr;
	while (std::getline(is, line)) {
		line = trim(stripComment(line));
		if (line.empty())
			continue;

		if (line.substr(0, 9) == ".function") {
			int id = 0;
			std::stringstream ss(line.substr(9));
			if (!(ss >> id) || !funcs.count(id))
				throw std::runtime_error("bad function id in line: " + line);
			FunctionObject *f = funcs[id];

			while (std::getline(is, line)) {
				line = trim(stripComment(line));
				if (line.empty())
					continue;

				// the number after a directive, and nothing else on the line
				auto directiveInt = [&](size_t skip, long long lo, long long hi) -> int {
					std::stringstream ds(line.substr(skip));
					long long v;
					std::string extra;
					if (!(ds >> v) || (ds >> extra) || v < lo || v > hi)
						throw std::runtime_error("bad directive in .yb file (expected one number from " + std::to_string(lo) + " to " + std::to_string(hi) + "): " + line);
					return (int)v;
				};
				if (line.substr(0, 5) == ".name") {
					std::string n = line.substr(5);
					if (trim(n).empty())
						throw std::runtime_error("'.name' has no value in .yb file");
					n.erase(0, n.find_first_not_of(" \t\""));
					if (!n.empty() && n.back() == '"')
						n.pop_back();
					f->name = unescapeString(n);
				} else if (line.substr(0, 7) == ".params") {
					int pCount = directiveInt(7, 0, 1000);
					for (int i = 0; i < pCount; i++) {
						if (!std::getline(is, line))
							throw std::runtime_error("wrong number of parameters in .yb file (unexpected end of file)");
						line.erase(0, line.find_first_not_of(" \t\r\n"));
						std::stringstream argss(line);
						ParamSpec p;
						std::string n;
						argss >> n;
						if (n.size() < 2 || n[0] != '"' || n.back() != '"')
							throw std::runtime_error("a parameter name in a .yb file needs quotes: " + line);
						n.erase(0, n.find_first_not_of(" \t\""));
						if (!n.empty() && n.back() == '"')
							n.pop_back();
						p.name = unescapeString(n);
						int m, t;
						int ic; // bit 0: const, bit 1: readOnly
						bool iv, ik;
						argss >> m >> t >> ic >> iv >> ik;
						std::string rest;
						if (argss.fail() || (argss >> rest) || m < 0 || m > (int)CopyMode::REF || t < 0 || t > (int)ValueType::BYTES || ic < 0 || ic > 3)
							throw std::runtime_error("bad parameter line in .yb file: " + line);
						p.mode = static_cast<CopyMode>(m);
						p.type = static_cast<ValueType>(t);
						p.isConst = ic & 1;
						p.readOnly = ic & 2;
						p.isVariadic = iv;
						p.isKwargs = ik;
						p.defaultValue = nullptr;

						std::getline(is, line); // optional ".type <spec>", then .default
						line = trim(stripComment(line));
						if (line.rfind(".type ", 0) == 0) {
							p.spec = parseSpecLine(line.substr(6));
							std::getline(is, line);
						}
						p.defaultChunk = loadChunkAssembly(is, funcs);
						f->params.push_back(p);
					}
				} else if (line.rfind(".returnSpec", 0) == 0) {
					if (trim(line.substr(11)).empty())
						throw std::runtime_error("'.returnSpec' has no value in .yb file");
					f->returnSpec = parseSpecLine(line.substr(12));
				} else if (line.substr(0, 11) == ".returnType") {
					f->returnType = static_cast<ValueType>(directiveInt(11, 0, (int)ValueType::BYTES));
				} else if (line.substr(0, 13) == ".returnsConst") {
					f->returnsConst = directiveInt(13, 0, 1);
				} else if (line.substr(0, 11) == ".returnsRef") {
					f->returnsRef = directiveInt(11, 0, 1);
				} else if (line.substr(0, 9) == ".usesSelf") {
					f->usesSelf = directiveInt(9, 0, 1);
				} else if (line.substr(0, 9) == ".captures") {
					f->captureSlots = directiveInt(9, 0, 120);
				} else if (line.substr(0, 9) == ".isCached") {
					f->isCached = directiveInt(9, 0, 1);
				} else if (line.substr(0, 10) == ".retChunks") {
					int v = directiveInt(10, 0, 1000);
					for (int i = 0; i < v; i++) {
						if (!std::getline(is, line)) // .retchunk
							throw std::runtime_error("wrong number of .retChunks in .yb file (unexpected end of file)");
						f->defaultRetChunks.push_back(loadChunkAssembly(is, funcs));
					}
				} else if (line.substr(0, 5) == ".body") {
					f->chunk = loadChunkAssembly(is, funcs);
					break;
				} else
					throw std::runtime_error("unknown directive in a function header in .yb file: " + line);
			}
		} else if (line == ".main") {
			mainChunk = loadChunkAssembly(is, funcs);
		}
	}
	return mainChunk;
}

static void verifyOne(Chunk *c, std::vector<Chunk *> &seen, int depth, int initDepth);

static void verifyFunction(FunctionObject *f, std::vector<Chunk *> &seen, int depth) {
	// a function frame starts with its parameters on the stack; a default expression sees the parameters before it
	if (!f->chunk)
		throw std::runtime_error("corrupt bytecode: function '" + f->name + "' has no code");
	verifyOne(f->chunk, seen, depth, (int)f->params.size() + f->captureSlots);
	for (size_t i = 0; i < f->params.size(); i++)
		if (f->params[i].defaultChunk)
			verifyOne(f->params[i].defaultChunk, seen, depth, (int)i);
	for (auto *rc : f->defaultRetChunks)
		if (rc)
			verifyOne(rc, seen, depth, 0);
}

// Abstract interpretation of the stack depth over the control-flow graph of one chunk (after the operand checks).
// Depth is exact for every instruction: operand-dependent effects (calls, BUILD_*, IMPORT, CLASS) are computed from the
// operand. Proves: no underflow, equal depth where paths join, local slots below the depth, every jump/try/switch/loop
// target is an instruction start, and execution never runs off the end. Handlers: the catch target of TRY_ENTER is entered
// at depth+1 (the VM cuts the stack back to the depth at TRY_ENTER and pushes the error). Values are not typed: a
// well-formed program given the wrong kind of value is a runtime error (checked on the VM's slow paths), not a crash.
static void checkFlow(Chunk *c, int initDepth) {
	const auto &code = c->code;
	const size_t N = code.size();
	auto bad = [&](size_t at, const std::string &why) {
		throw std::runtime_error("corrupt bytecode at offset " + std::to_string(at) + ": " + why);
	};
	if (N == 0)
		throw std::runtime_error("corrupt bytecode: empty code");
	std::vector<uint8_t> isStart(N + 1, 0);
	for (size_t i = 0; i < N; i += 1 + operandBytes(code, i))
		isStart[i] = 1;
	// SPREAD_EXPAND rewrites the argument count of the CALL/INVOKE right after it, so the two are checked as one
	// instruction and nothing else may enter the call
	std::vector<uint8_t> fusedCall(N + 1, 0);
	for (size_t i = 0; i < N; i += 1 + operandBytes(code, i))
		if ((OpCode)code[i] == OpCode::OP_SPREAD_EXPAND) {
			size_t call = i + 2;
			OpCode want = i + 1 < N && code[i + 1] == 0 ? OpCode::OP_CALL : OpCode::OP_INVOKE;
			if (i + 1 >= N || code[i + 1] > 1 || call >= N || (OpCode)code[call] != want || call + operandBytes(code, call) >= N)
				bad(i, "SPREAD_EXPAND is not followed by its call");
			fusedCall[call] = 1;
		}
	std::vector<int> depthAt(N, -1);
	std::vector<size_t> work;
	auto flow = [&](size_t from, long long to, int d) {
		if (to < 0 || (size_t)to >= N)
			bad(from, "execution leaves the code (jump target or fall-through past the end)");
		if (!isStart[to])
			bad(from, "jump into the middle of an instruction");
		if (fusedCall[to])
			bad(from, "jump into a spread call");
		if (depthAt[to] < 0) {
			depthAt[to] = d;
			work.push_back(to);
		} else if (depthAt[to] != d)
			bad(from, "stack depth differs where paths join (" + std::to_string(depthAt[to]) + " vs " + std::to_string(d) + ")");
	};
	flow(0, 0, initDepth);
	auto u16 = [&](size_t k) { return (long long)((code[k] << 8) | code[k + 1]); };
	struct Edge {
		long long to;
		int depth;
	};
	while (!work.empty()) {
		size_t i = work.back();
		work.pop_back();
		const int d = depthAt[i];
		const OpCode op = (OpCode)code[i] == OpCode::OP_WIDE && i + 2 < N ? (OpCode)code[i + 2] : (OpCode)code[i]; // a wide name operand changes no stack effect
		const size_t n = operandBytes(code, i);
		const long long next = (long long)(i + 1 + n);
		int pops = 0, pushes = 0, need = 0, slotAt = -1, slotSlack = 0;
		bool falls = true;
		std::vector<Edge> extra; // edges whose depth is given relative to the depth after the instruction when `rel`
		bool rel = false;
		switch (op) {
		case OpCode::OP_CONSTANT: case OpCode::OP_CONSTANT_LONG: case OpCode::OP_TRUE: case OpCode::OP_FALSE: case OpCode::OP_BUILD_LIST_CONST:
		case OpCode::OP_NONE: case OpCode::OP_NOTYPE: case OpCode::OP_GET_VAR: case OpCode::OP_REF_VAR: case OpCode::OP_SHIELD_BEGIN:
			pushes = 1;
			break;
		case OpCode::OP_GET_LOCAL: case OpCode::OP_REF_LOCAL:
			pushes = 1;
			slotAt = (int)i + 1;
			break;
		case OpCode::OP_SUPER:
			pushes = 1;
			need = 1; // reads the first slot of the frame
			break;
		case OpCode::OP_DEFINE_VAR: case OpCode::OP_POP: case OpCode::OP_POP_CHECK: case OpCode::OP_REPL_PRINT:
			pops = 1;
			break;
		case OpCode::OP_SET_VAR: case OpCode::OP_SET_FLAGS: case OpCode::OP_DEBUG_NAME: case OpCode::OP_CHECK_TYPE:
		case OpCode::OP_JUMP_IF_FALSE: case OpCode::OP_JUMP_IF_NOT_OBJECT: case OpCode::OP_JUMP_SET_OR: case OpCode::OP_JUMP_SET_AND: case OpCode::OP_SWITCH_TABLE:
			need = 1;
			break;
		case OpCode::OP_SET_LOCAL:
			need = 1;
			slotAt = (int)i + 1;
			break;
		case OpCode::OP_SET_LOCAL_POP: case OpCode::OP_ARITH_LOCAL:
			pops = 1;
			slotAt = (int)i + 1;
			break;
		case OpCode::OP_SHIELD_END:
			slotAt = (int)i + 1;
			break;
		case OpCode::OP_SKIP_ITER:
			pops = 1;
			slotAt = (int)i + 1;
			slotSlack = 1;
			break;
		case OpCode::OP_INC_LOCAL:
		case OpCode::OP_JUMP_IF_NOT_LT:
			slotAt = (int)i + 1;
			break;
		case OpCode::OP_IS_IN_CONST: // pops the item, pushes the result
		case OpCode::OP_DEEP_COPY: case OpCode::OP_SHALLOW_COPY: case OpCode::OP_BIND_ALIAS: case OpCode::OP_REF_PROPERTY: case OpCode::OP_DELETE:
		case OpCode::OP_NOT: case OpCode::OP_NEGATE: case OpCode::OP_BITWISE_NOT: case OpCode::OP_GET_PROPERTY:
		case OpCode::OP_INC_PROPERTY: case OpCode::OP_LIST_TO_TUPLE: case OpCode::OP_LIST_TO_VECTOR: case OpCode::OP_TO_STREAM:
			pops = pushes = 1;
			break;
		case OpCode::OP_ADD: case OpCode::OP_SUB: case OpCode::OP_MUL: case OpCode::OP_DIV: case OpCode::OP_FAST_IADD:
		case OpCode::OP_FAST_ISUB: case OpCode::OP_FAST_IMUL: case OpCode::OP_FAST_IDIV: case OpCode::OP_FAST_FADD:
		case OpCode::OP_FAST_FSUB: case OpCode::OP_FAST_FMUL: case OpCode::OP_FAST_FDIV: case OpCode::OP_FAST_SADD:
		case OpCode::OP_FLOOR_DIV: case OpCode::OP_MOD: case OpCode::OP_POW: case OpCode::OP_IADD: case OpCode::OP_ISUB:
		case OpCode::OP_IMUL: case OpCode::OP_IDIV: case OpCode::OP_IFLOOR_DIV: case OpCode::OP_IMOD: case OpCode::OP_IPOW:
		case OpCode::OP_EQ: case OpCode::OP_NEQ: case OpCode::OP_LT: case OpCode::OP_GT: case OpCode::OP_LTE:
		case OpCode::OP_GTE: case OpCode::OP_COLON: case OpCode::OP_STRICT_NEQ: case OpCode::OP_XOR: case OpCode::OP_IS:
		case OpCode::OP_IS_NOT: case OpCode::OP_STRICT_EQ: case OpCode::OP_IS_IN: case OpCode::OP_IS_NOT_IN:
		case OpCode::OP_NXOR: case OpCode::OP_NAND: case OpCode::OP_NOR: case OpCode::OP_BITWISE_AND:
		case OpCode::OP_SET_OR: case OpCode::OP_SET_AND: case OpCode::OP_SET_XOR: case OpCode::OP_BITWISE_OR: case OpCode::OP_BITWISE_XOR: case OpCode::OP_BITWISE_SHL: case OpCode::OP_BITWISE_SHR:
		case OpCode::OP_REF_INDEX: case OpCode::OP_REF_INDEX_ARG: case OpCode::OP_GET_INDEX: case OpCode::OP_INC_INDEX: case OpCode::OP_SET_PROPERTY:
			pops = 2;
			pushes = 1;
			break;
		case OpCode::OP_SET_INDEX: case OpCode::OP_BUILD_RANGE: case OpCode::OP_BUILD_SLICE:
			pops = 3;
			pushes = 1;
			break;
		case OpCode::OP_DUP:
			need = 1;
			pushes = 1;
			break;
		case OpCode::OP_DUP_2:
			need = 2;
			pushes = 2;
			break;
		case OpCode::OP_UNPACK_DICT:
		case OpCode::OP_UNPACK_DICT_REF:
			pops = 1;
			pushes = 2;
			break;
		case OpCode::OP_SPREAD_ARG: // [list, value] -> [list]
			pops = 1;
			need = 2;
			break;
		case OpCode::OP_UNPACK_N:
			pops = 1;
			pushes = code[i + 1] & 0x7f; // 0x80: the new locals are const
			break;
		case OpCode::OP_UNPACK_STREAMS:
			pops = 1;
			pushes = code[i + 1];
			break;
		case OpCode::OP_INCDEC: // postfix keeps the old value under the new one
			pops = pushes = 1;
			need = (code[i + 1] & 2) ? 2 : 1;
			break;
		case OpCode::OP_SPREAD_EXPAND: // with its call: [list, callee] or [receiver, list] -> [result]
			pops = 2;
			pushes = 1;
			falls = false;
			extra.push_back({(long long)i + 2 + 1 + (long long)operandBytes(code, i + 2), d - 1});
			break;
		case OpCode::OP_BUILD_LIST: case OpCode::OP_BUILD_TUPLE: case OpCode::OP_BUILD_SET: case OpCode::OP_BUILD_DICT:
		case OpCode::OP_BUILD_VECTOR: case OpCode::OP_BUILD_FSTRING:
			pops = code[i + 1];
			pushes = 1;
			break;
		case OpCode::OP_POP_UNDER:
			pops = code[i + 1] + 1;
			pushes = 1;
			break;
		case OpCode::OP_CLASS:
			pops = code[i + 1] + 1;
			pushes = 1;
			break;
		case OpCode::OP_METHOD: case OpCode::OP_CLASS_FIELD:
			pops = 1;
			need = 2; // the class stays below the value
			break;
		case OpCode::OP_LIST_APPEND: case OpCode::OP_SET_ADD: // the target sits below the comprehension's stream, index and loop variable
			pops = 1; // the operand says how far below the top (after the pop) the container sits
			if (code[i + 1] == 0)
				bad(i, "append target distance is zero");
			need = 1 + code[i + 1];
			break;
		case OpCode::OP_DICT_SET:
			pops = 2;
			if (code[i + 1] == 0)
				bad(i, "dict target distance is zero");
			need = 2 + code[i + 1];
			break;
		case OpCode::OP_CALL: case OpCode::OP_INVOKE:
			pops = code[i + n] + 1; // the argument count is the last operand
			pushes = 1;
			break;
		case OpCode::OP_IMPORT:
			pops = (code[i + 1] & 0x7f) + 1; // bit 7: a local import
			pushes = (code[i + 1] & 0x7f) ? (code[i + 1] & 0x7f) : 1;
			break;
		case OpCode::OP_CATCH:
			need = 1;
			pushes = 1;
			break;
		case OpCode::OP_DEFINE_REF:
			pops = (OpCode)code[i + ((OpCode)code[i] == OpCode::OP_WIDE ? 4 : 2)] == OpCode::OP_REF_INDEX ? 2 : 0;
			break;
		case OpCode::OP_CTLE_TICK: case OpCode::OP_SET_REF: case OpCode::OP_TRY_EXIT: case OpCode::OP_END_FINALLY:
			break;
		case OpCode::OP_JUMP:
			falls = false;
			extra.push_back({(long long)i + 3 + u16(i + 1), 0});
			rel = true;
			break;
		case OpCode::OP_LOOP:
			falls = false;
			extra.push_back({(long long)i + 3 - u16(i + 1), 0});
			rel = true;
			break;
		case OpCode::OP_POP_JUMP_IF_FALSE:
			pops = 1;
			extra.push_back({(long long)i + 3 + u16(i + 1), 0});
			rel = true;
			break;
		case OpCode::OP_FOR_ITER: // streams..., index; a step pushes one value per stream, the end jumps with the stack as it is
			need = code[i + 3] + 1;
			pushes = code[i + 3];
			extra.push_back({(long long)i + 3 + u16(i + 1), d});
			break;
		case OpCode::OP_RETURN:
			pops = 1;
			falls = false;
			break;
		case OpCode::OP_THROW: // an uncaught Warning is printed and execution goes on after the throw
			pops = 2;
			break;
		case OpCode::OP_RETHROW:
			pops = 1;
			falls = false;
			break;
		case OpCode::OP_TRY_ENTER:
			extra.push_back({(long long)i + 1 + u16(i + 1), d + 1});
			if (u16(i + 3))
				extra.push_back({(long long)i + 1 + u16(i + 3), d});
			break;
		case OpCode::OP_BREAK: case OpCode::OP_CONTINUE: case OpCode::OP_SKIP: // early-exit marks (programs that spawn): no stack effect, execution goes on
			break;
		default: // MULTI_SET, AND, OR, IN, INCREMENT, ..., OMIT: the compiler never emits them. A new instruction must get a case above: one missing here once let code run past its end
			bad(i, "instruction " + opToMnemonic(op) + " is not used in compiled files");
		}
		if (op == OpCode::OP_JUMP_IF_NOT_LT)
			extra.push_back({next + u16(i + 3), d});
		if (op == OpCode::OP_JUMP_IF_FALSE || op == OpCode::OP_JUMP_IF_NOT_OBJECT || op == OpCode::OP_JUMP_SET_OR || op == OpCode::OP_JUMP_SET_AND)
			extra.push_back({(long long)i + 3 + u16(i + 1), d});
		if (op == OpCode::OP_SWITCH_TABLE)
			for (size_t k = 0; k < code[i + 2]; k++)
				extra.push_back({(long long)(i + 3 + 2 * k) + 2 + u16(i + 3 + 2 * k), d});
		if (d < pops || d < need)
			bad(i, "stack underflow in " + opToMnemonic(op) + " (needs " + std::to_string(std::max(pops, need)) + " values, has " + std::to_string(d) + ")");
		if (slotAt >= 0 && (int)code[slotAt] >= d - slotSlack)
			bad(i, "local slot " + std::to_string((int)code[slotAt]) + " does not exist here in " + opToMnemonic(op) + " (stack has " + std::to_string(d) + ")");
		const int nd = d - pops + pushes;
		if (nd > 60000)
			bad(i, "stack grows without bound");
		for (auto &e : extra)
			flow(i, e.to, rel ? nd : e.depth);
		if (op == OpCode::OP_INC_LOCAL) { // the VM skips the SET_LOCAL_POP that follows
			if (i + 3 >= N || (OpCode)code[i + 2] != OpCode::OP_SET_LOCAL_POP)
				bad(i, "INC_LOCAL is not followed by SET_LOCAL_POP");
			flow(i, (long long)i + 4, d);
			continue;
		}
		if (falls)
			flow(i, next, nd);
	}
}

static void verifyOne(Chunk *c, std::vector<Chunk *> &seen, int depth, int initDepth) {
	if (depth > 100)
		throw std::runtime_error("corrupt bytecode: functions nested too deeply");
	for (Chunk *s : seen)
		if (s == c)
			return;
	seen.push_back(c);
	const auto &code = c->code;
	auto bad = [&](size_t at, const std::string &why) {
		throw std::runtime_error("corrupt bytecode at offset " + std::to_string(at) + ": " + why);
	};
	if (c->lines.size() != code.size() || c->columns.size() != code.size())
		throw std::runtime_error("corrupt bytecode: line table does not match the code");
	for (size_t i = 0; i < code.size();) {
		if ((code[i] > (uint8_t)OpCode::OP_BUILD_LIST_CONST && code[i] < (uint8_t)OpCode::OP_JUMP_SET_OR) || code[i] > (uint8_t)OpCode::OP_REF_INDEX_ARG)
			bad(i, "unknown instruction " + std::to_string((int)code[i]));
		OpCode op = (OpCode)code[i];
		size_t n = operandBytes(code, i);
		if (n > 0 && i + n >= code.size())
			bad(i, "instruction " + opToMnemonic(op) + " runs past the end of the code");
		auto constAt = [&](size_t idx, ValueType want, bool any) {
			if (idx >= c->constants.size())
				bad(i, "constant index " + std::to_string(idx) + " out of range in " + opToMnemonic(op));
			if (!any && c->constants[idx].type != want)
				bad(i, "constant " + std::to_string(idx) + " in " + opToMnemonic(op) + " has the wrong type");
		};
		auto constIdx = [&](size_t k) { constAt(code[k], ValueType::NOTYPE, true); };
		size_t wideHi = 0; // OP_WIDE: the high byte of the wrapped instruction's name operand
		auto nameIdx = [&](size_t k) { constAt(wideHi + code[k], ValueType::STRING, false); };
		size_t at0 = i; // where the instruction being checked starts (past an OP_WIDE prefix)
		if (op == OpCode::OP_WIDE) {
			if (i + 2 >= code.size() || code[i + 2] > (uint8_t)OpCode::OP_REF_INDEX_ARG || (code[i + 2] > (uint8_t)OpCode::OP_BUILD_LIST_CONST && code[i + 2] < (uint8_t)OpCode::OP_JUMP_SET_OR) || (OpCode)code[i + 2] == OpCode::OP_WIDE)
				bad(i, "OP_WIDE is not followed by an instruction");
			switch ((OpCode)code[i + 2]) {
			case OpCode::OP_GET_VAR: case OpCode::OP_SET_VAR: case OpCode::OP_DEFINE_VAR: case OpCode::OP_GET_PROPERTY:
			case OpCode::OP_SET_PROPERTY: case OpCode::OP_INVOKE: case OpCode::OP_DEBUG_NAME: case OpCode::OP_REF_VAR:
			case OpCode::OP_REF_PROPERTY: case OpCode::OP_INC_PROPERTY: case OpCode::OP_CLASS_FIELD: case OpCode::OP_CHECK_TYPE:
			case OpCode::OP_DEFINE_REF: case OpCode::OP_SET_REF: case OpCode::OP_CATCH:
				break;
			default:
				bad(i, "OP_WIDE before an instruction without a name operand");
			}
			wideHi = (size_t)code[i + 1] << 8;
			op = (OpCode)code[i + 2];
			at0 = i + 2;
		}
		switch (op) {
		case OpCode::OP_CONSTANT:
			constIdx(at0 + 1);
			break;
		case OpCode::OP_CONSTANT_LONG:
			constAt((code[at0 + 1] << 8) | code[at0 + 2], ValueType::NOTYPE, true);
			break;
		case OpCode::OP_BUILD_LIST_CONST:
			constAt((code[at0 + 1] << 8) | code[at0 + 2], ValueType::LIST, false);
			break;
		case OpCode::OP_IS_IN_CONST: {
			const size_t idx = (code[at0 + 1] << 8) | code[at0 + 2];
			constAt(idx, ValueType::NOTYPE, true);
			const ValueType ct = c->constants[idx].type;
			if (ct != ValueType::LIST && ct != ValueType::TUPLE && ct != ValueType::SET)
				bad(i, "constant " + std::to_string(idx) + " in " + opToMnemonic(op) + " has the wrong type");
			break;
		}
		case OpCode::OP_GET_VAR: case OpCode::OP_SET_VAR: case OpCode::OP_DEFINE_VAR: case OpCode::OP_GET_PROPERTY:
		case OpCode::OP_SET_PROPERTY: case OpCode::OP_INVOKE: case OpCode::OP_DEBUG_NAME: case OpCode::OP_REF_VAR:
		case OpCode::OP_REF_PROPERTY: case OpCode::OP_INC_PROPERTY:
			nameIdx(at0 + 1);
			break;
		case OpCode::OP_CLASS_FIELD:
			nameIdx(at0 + 2);
			break;
		case OpCode::OP_DEFINE_REF: case OpCode::OP_SET_REF:
			nameIdx(at0 + 1);
			wideHi = 0; // the prefix belongs to the first name; the target has its own
			if ((OpCode)code[at0 + 2] == OpCode::OP_REF_VAR)
				nameIdx(at0 + 3);
			else if ((OpCode)code[at0 + 2] == OpCode::OP_WIDE) {
				if ((OpCode)code[at0 + 4] != OpCode::OP_REF_VAR)
					bad(i, "a wide reference target is not a variable");
				wideHi = (size_t)code[at0 + 3] << 8;
				nameIdx(at0 + 5);
			}
			break;
		case OpCode::OP_CHECK_TYPE:
			if (code[at0 + 1] >= c->typeSpecs.size() || !c->typeSpecs[code[at0 + 1]])
				bad(i, "type spec index out of range");
			nameIdx(at0 + 2);
			break;
		case OpCode::OP_CATCH:
			for (size_t k = 0; k < code[at0 + 1]; k++)
				nameIdx(at0 + 2 + k);
			break;
		case OpCode::OP_JUMP_IF_NOT_LT:
			constAt(code[at0 + 2], ValueType::INT, false);
			break;
		case OpCode::OP_SWITCH_TABLE:
			constAt(code[at0 + 1], ValueType::INT, false);
			break;
		default:
			break;
		}
		i += 1 + n;
	}
	checkFlow(c, initDepth);
	for (const Value &v : c->constants)
		if (v.type == ValueType::FUNCTION && v.ref)
			verifyFunction(static_cast<FunctionObject *>(v.ref.get()), seen, depth + 1);
}

void verifyChunk(Chunk *chunk) {
	std::vector<Chunk *> seen;
	verifyOne(chunk, seen, 0, 0);
}
