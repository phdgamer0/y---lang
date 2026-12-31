#include "ylang/serialization.hpp"
#include <cstring>
#include <stdexcept>

// ---- bounds-checked reading: a short or corrupt file raises runtime_error, never reads past the end ----
[[noreturn]] static void corrupt(const char *what) { throw std::runtime_error(std::string("corrupt or truncated file (") + what + ")"); }

static uint64_t bytesLeft(std::istream &is) {
	auto here = is.tellg();
	if (here == std::streampos(-1))
		return 0;
	is.seekg(0, std::ios::end);
	auto end = is.tellg();
	is.seekg(here);
	return end > here ? (uint64_t)(end - here) : 0;
}
static void rd(std::istream &is, void *dst, size_t n, const char *what = "unexpected end of file") {
	is.read(static_cast<char *>(dst), n);
	if ((size_t)is.gcount() != n)
		corrupt(what);
}
template <class T> static T rdv(std::istream &is) {
	T v;
	rd(is, &v, sizeof v);
	return v;
}
// a flag is one byte, 0 or 1: any other byte put straight into a bool is undefined behaviour (a damaged file has them)
template <> bool rdv<bool>(std::istream &is) {
	unsigned char b;
	rd(is, &b, 1);
	if (b > 1)
		corrupt("a flag byte is neither 0 nor 1");
	return b == 1;
}
// a count read from the file must fit in what is left (each item takes at least itemBytes)
static uint32_t rdCount(std::istream &is, uint64_t itemBytes, const char *what) {
	uint32_t n = rdv<uint32_t>(is);
	if ((uint64_t)n * itemBytes > bytesLeft(is))
		corrupt(what);
	return n;
}
static int &loadDepth() {
	static int d = 0;
	return d;
}
struct DepthGuard {
	DepthGuard() {
		if (++loadDepth() > 200)
			corrupt("constants nested too deeply");
	}
	~DepthGuard() { --loadDepth(); }
};

static uint32_t g_ymcVersion = YMC_FORMAT_VERSION; // the version being written or read (chunks carry capture names from version 3 on)
static const char YMC_MAGIC[4] = {'Y', 'M', 'C', '\x1a'};

uint64_t hashSource(const std::string &text) {
	uint64_t h = 1469598103934665603ULL;
	for (unsigned char c : text)
		h = (h ^ c) * 1099511628211ULL;
	return h;
}

void saveCompiled(Chunk *chunk, std::ostream &os, const CompiledSource &src) {
	os.write(YMC_MAGIC, 4);
	uint32_t version = ymcVersionFor(src.strict || src.release || src.module);
	g_ymcVersion = version;
	os.write(reinterpret_cast<const char *>(&version), sizeof version);
	saveString(src.path, os);
	os.write(reinterpret_cast<const char *>(&src.size), sizeof src.size);
	os.write(reinterpret_cast<const char *>(&src.hash), sizeof src.hash);
	if (src.strict || src.release || src.module) {
		uint8_t flags = (src.strict ? 1 : 0) | (src.release ? 2 : 0) | (src.module ? 4 : 0);
		os.write(reinterpret_cast<const char *>(&flags), 1);
	}
	saveChunk(chunk, os);
}

Chunk *loadCompiled(std::istream &is, CompiledSource &src) {
	char magic[4] = {0, 0, 0, 0};
	is.read(magic, 4);
	if (is.gcount() != 4 || std::memcmp(magic, YMC_MAGIC, 4) != 0)
		throw std::runtime_error("not a ymm compiled file (missing header); it was made by an older ymm or is damaged: recompile it from the .ymm source with `ymm -c`");
	uint32_t version = rdv<uint32_t>(is);
	if (!ymcVersionKnown(version))
		throw std::runtime_error("compiled with bytecode format version " + std::to_string(version) + " but this ymm reads versions " + std::to_string(YMC_FORMAT_VERSION) + " to " + std::to_string(YMC_FORMAT_VERSION_FLAGS_WIDE) + ": recompile it from the .ymm source with `ymm -c`");
	g_ymcVersion = version;
	src.path = loadString(is);
	src.size = rdv<uint64_t>(is);
	src.hash = rdv<uint64_t>(is);
	if (ymcVersionHasFlags(version))
	{
		uint8_t fl = rdv<uint8_t>(is);
		src.strict = (fl & 1) != 0;
		src.release = (fl & 2) != 0;
		src.module = (fl & 4) != 0;
	}
	std::unique_ptr<Chunk> chunk(loadChunk(is));
	if (is.peek() != std::char_traits<char>::eof())
		throw std::runtime_error("damaged compiled file: unexpected bytes after the program; recompile it from the .ymm source with `ymm -c`");
	return chunk.release();
}

void saveString(const std::string &str, std::ostream &os) {
	uint32_t len = (uint32_t)str.length();
	os.write(reinterpret_cast<const char *>(&len), sizeof(len));
	if (len > 0) {
		os.write(str.c_str(), len);
	}
}

std::string loadString(std::istream &is) {
	uint32_t len = rdCount(is, 1, "string longer than the file");
	if (len == 0)
		return "";
	std::string str(len, '\0');
	rd(is, &str[0], len);
	return str;
}

// a declared type travels as its canonical text ("" = none)
static void saveSpec(const std::shared_ptr<TypeSpec> &spec, std::ostream &os) { saveString(spec ? spec->storeText() : "", os); }
static std::shared_ptr<TypeSpec> loadSpec(std::istream &is) {
	std::string text = loadString(is);
	return text.empty() ? nullptr : parseTypeSpecText(text);
}

void saveChunk(Chunk *chunk, std::ostream &os) {
	if (!chunk) {
		uint32_t zero = 0;
		os.write(reinterpret_cast<const char *>(&zero), sizeof(zero));
		return;
	}
	uint32_t codeSize = (uint32_t)chunk->code.size();
	os.write(reinterpret_cast<const char *>(&codeSize), sizeof(codeSize));
	if (codeSize > 0) {
		std::vector<uint8_t> plain = chunk->code; // a chunk that already ran carries quickened opcodes: write the originals
		for (size_t i = 0; i < chunk->quickOrig.size() && i < plain.size(); i++)
			if (chunk->quickOrig[i])
				plain[i] = chunk->quickOrig[i];
		os.write(reinterpret_cast<const char *>(plain.data()), codeSize);
	}

	uint32_t constSize = (uint32_t)chunk->constants.size();
	os.write(reinterpret_cast<const char *>(&constSize), sizeof(constSize));
	for (const Value &v : chunk->constants) {
		saveValue(v, os);
	}

	uint32_t linesSize = (uint32_t)chunk->lines.size();
	os.write(reinterpret_cast<const char *>(&linesSize), sizeof(linesSize));
	if (linesSize > 0)
		os.write(reinterpret_cast<const char *>(chunk->lines.data()), linesSize * sizeof(int));

	uint32_t colsSize = (uint32_t)chunk->columns.size();
	os.write(reinterpret_cast<const char *>(&colsSize), sizeof(colsSize));
	if (colsSize > 0)
		os.write(reinterpret_cast<const char *>(chunk->columns.data()), colsSize * sizeof(int));

	uint32_t specCount = (uint32_t)chunk->typeSpecs.size();
	os.write(reinterpret_cast<const char *>(&specCount), sizeof(specCount));
	for (const auto &spec : chunk->typeSpecs)
		saveSpec(spec, os);
	if (ymcVersionHasCaps(g_ymcVersion)) {
		uint32_t n = (uint32_t)chunk->captureNames.size();
		os.write(reinterpret_cast<const char *>(&n), sizeof(n));
		for (const auto &nm : chunk->captureNames)
			saveString(nm, os);
	}
}

Chunk *loadChunk(std::istream &is) {
	DepthGuard depth;
	std::unique_ptr<Chunk> chunk(new Chunk());
	uint32_t codeSize = rdCount(is, 1, "code size");
	if (codeSize > 0) {
		chunk->code.resize(codeSize);
		rd(is, chunk->code.data(), codeSize);
	}
	uint32_t constSize = rdCount(is, 2, "constant count");
	for (uint32_t i = 0; i < constSize; ++i) {
		chunk->constants.push_back(loadValue(is));
		Chunk::markLiteral(chunk->constants.back());
	}

	uint32_t linesSize = rdCount(is, sizeof(int), "line table size");
	if (linesSize > 0) {
		chunk->lines.resize(linesSize);
		rd(is, chunk->lines.data(), linesSize * sizeof(int));
	}
	uint32_t colsSize = rdCount(is, sizeof(int), "column table size");
	if (colsSize > 0) {
		chunk->columns.resize(colsSize);
		rd(is, chunk->columns.data(), colsSize * sizeof(int));
	}
	uint32_t specCount = rdCount(is, 4, "type spec count");
	for (uint32_t i = 0; i < specCount; ++i)
		chunk->typeSpecs.push_back(loadSpec(is));
	if (ymcVersionHasCaps(g_ymcVersion)) {
		uint32_t n = rdCount(is, 4, "capture name count");
		for (uint32_t i = 0; i < n; ++i)
			chunk->captureNames.push_back(loadString(is));
	}
	return chunk.release();
}

void saveFunction(FunctionObject *func, std::ostream &os) {
	uint32_t numParams = (uint32_t)func->params.size();
	os.write(reinterpret_cast<const char *>(&numParams), sizeof(numParams));
	for (auto &p : func->params) {
		saveString(p.name, os);
		os.write(reinterpret_cast<const char *>(&p.mode), sizeof(p.mode));
		os.write(reinterpret_cast<const char *>(&p.type), sizeof(p.type));
		const uint8_t cr = (p.isConst ? 1 : 0) | (p.readOnly ? 2 : 0); // an older file has 0 or 1 here
		os.write(reinterpret_cast<const char *>(&cr), 1);
		os.write(reinterpret_cast<const char *>(&p.isVariadic), sizeof(p.isVariadic));
		os.write(reinterpret_cast<const char *>(&p.isKwargs), sizeof(p.isKwargs));
		saveSpec(p.spec, os);
		bool hasDefault = p.defaultChunk != nullptr;
		os.write(reinterpret_cast<const char *>(&hasDefault), sizeof(hasDefault));
		if (hasDefault)
			saveChunk(p.defaultChunk, os);
	}
	os.write(reinterpret_cast<const char *>(&func->returnType), sizeof(func->returnType));
	saveSpec(func->returnSpec, os);

	uint32_t numRetChunks = (uint32_t)func->defaultRetChunks.size();
	os.write(reinterpret_cast<const char *>(&numRetChunks), sizeof(numRetChunks));
	for (auto *rc : func->defaultRetChunks) {
		saveChunk(rc, os);
	}

	{ // bit 0: returnsConst; bit 1: usesSelf (an older file has 0 or 1 here)
		uint8_t rc = (func->returnsConst ? 1 : 0) | (func->usesSelf ? 2 : 0);
		os.write(reinterpret_cast<const char *>(&rc), 1);
	}
	os.write(reinterpret_cast<const char *>(&func->isCached), sizeof(func->isCached));
	{ // bit 0: returnsRef; the bits above: closure capture slots (0 for every other function: such a file is byte-identical to an older one)
		uint8_t rr = (func->returnsRef ? 1 : 0) | (uint8_t)(func->captureSlots << 1);
		os.write(reinterpret_cast<const char *>(&rr), 1);
	}
	saveString(func->name, os);

	bool hasChunk = func->chunk != nullptr;
	os.write(reinterpret_cast<const char *>(&hasChunk), sizeof(hasChunk));
	if (hasChunk)
		saveChunk(func->chunk, os);
}

FunctionObject *loadFunction(std::istream &is) {
	uint32_t numParams = rdCount(is, 8, "parameter count");
	std::vector<ParamSpec> params;
	for (uint32_t i = 0; i < numParams; ++i) {
		ParamSpec p;
		p.name = loadString(is);
		rd(is, &p.mode, sizeof(p.mode));
		rd(is, &p.type, sizeof(p.type));
		const uint8_t cr = rdv<uint8_t>(is);
		p.isConst = cr & 1;
		p.readOnly = cr & 2;
		p.isVariadic = rdv<bool>(is);
		p.isKwargs = rdv<bool>(is);
		if ((int)p.mode < 0 || (int)p.mode > (int)CopyMode::REF || (int)p.type < 0 || (int)p.type > (int)ValueType::BYTES)
			throw std::runtime_error("damaged compiled file: bad parameter type");
		p.spec = loadSpec(is);
		bool hasDefault = rdv<bool>(is);
		p.defaultChunk = hasDefault ? loadChunk(is) : nullptr;
		p.defaultValue = nullptr;
		params.push_back(p);
	}

	ValueType returnType = rdv<ValueType>(is);
	if ((int)returnType < 0 || (int)returnType > (int)ValueType::BYTES)
		throw std::runtime_error("damaged compiled file: bad return type");
	std::shared_ptr<TypeSpec> returnSpec = loadSpec(is);

	uint32_t numRetChunks = rdCount(is, 4, "return chunk count");
	std::vector<Chunk *> defaultRetChunks;
	defaultRetChunks.reserve(numRetChunks);
	for (uint32_t i = 0; i < numRetChunks; ++i)
		defaultRetChunks.push_back(loadChunk(is));

	uint8_t rcByte = rdv<uint8_t>(is);
	bool returnsConst = (rcByte & 1) != 0;
	bool isCached = rdv<bool>(is);
	uint8_t rrByte = rdv<uint8_t>(is);
	bool returnsRef = (rrByte & 1) != 0;
	int captureSlots = rrByte >> 1;
	std::string name = loadString(is);

	bool hasChunk = rdv<bool>(is);
	Chunk *chunk = hasChunk ? loadChunk(is) : nullptr;

	FunctionObject *func = new FunctionObject(params, returnType, std::vector<Expr *>(), returnsConst, std::vector<Stmt *>(), nullptr, isCached, chunk, returnsRef);
	func->defaultRetChunks = std::move(defaultRetChunks);
	func->returnSpec = std::move(returnSpec);
	func->name = name;
	func->captureSlots = captureSlots;
	func->usesSelf = (rcByte & 2) != 0;
	return func;
}

void saveValue(const Value &v, std::ostream &os) {
	uint8_t type = static_cast<uint8_t>(v.type);
	if ((v.type == ValueType::INT || v.type == ValueType::FLOAT) && (v.fw & 0x40))
		type |= 0x80; // a literal operand (FW_LITERAL)
	os.write(reinterpret_cast<const char *>(&type), sizeof(type));
	os.write(reinterpret_cast<const char *>(&v.isConst), sizeof(v.isConst));

	switch (v.type) {
	case ValueType::INT:
		os.write(reinterpret_cast<const char *>(&v.iVal), sizeof(v.iVal));
		break;
	case ValueType::FLOAT:
		os.write(reinterpret_cast<const char *>(&v.fVal), sizeof(v.fVal));
		break;
	case ValueType::FIXED: // kind byte, then the 8 bytes of the union
		os.write(reinterpret_cast<const char *>(&v.fw), sizeof(v.fw));
		os.write(reinterpret_cast<const char *>(&v.iVal), sizeof(v.iVal));
		break;
	case ValueType::BOOL:
		os.write(reinterpret_cast<const char *>(&v.bVal), sizeof(v.bVal));
		break;
	case ValueType::STRING:
		saveString(v.asString(), os);
		break;
	case ValueType::BYTES: { // b"..." / <<engrave>>: length, then the bytes
		auto &d = static_cast<BytesObject *>(v.ref.get())->data;
		uint32_t n = (uint32_t)d.size();
		os.write(reinterpret_cast<const char *>(&n), sizeof(n));
		os.write(reinterpret_cast<const char *>(d.data()), n);
		break;
	}
	case ValueType::FUNCTION:
		saveFunction(static_cast<FunctionObject *>(v.ref.get()), os);
		break;
	case ValueType::BIGINT: {
		auto *big = static_cast<BigIntObject *>(v.ref.get());
		os.write(reinterpret_cast<const char *>(&big->isNegative), sizeof(big->isNegative));
		uint32_t n = (uint32_t)big->chunks.size();
		os.write(reinterpret_cast<const char *>(&n), sizeof(n));
		os.write(reinterpret_cast<const char *>(big->chunks.data()), n * sizeof(uint32_t));
		break;
	}
	case ValueType::LIST:
		saveValues(static_cast<ListObject *>(v.ref.get())->elements, os);
		break;
	case ValueType::TUPLE:
		saveValues(static_cast<TupleObject *>(v.ref.get())->elements, os);
		break;
	case ValueType::VECTOR:
		saveValues(static_cast<VectorObject *>(v.ref.get())->elements, os);
		break;
	case ValueType::SET: {
		auto &el = static_cast<SetObject *>(v.ref.get())->elements;
		saveValues(std::vector<Value>(el.begin(), el.end()), os);
		break;
	}
	case ValueType::DICT: {
		std::vector<Value> flat;
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items) {
			flat.push_back(kv.first);
			flat.push_back(kv.second);
		}
		saveValues(flat, os);
		break;
	}
	case ValueType::NOTYPE:
	case ValueType::NONE:
	case ValueType::OMIT_MARKER:
		break;
	default:
		// a silently skipped constant would corrupt the file; fail the compile instead
		throw std::runtime_error("cannot save a constant of type " + std::to_string((int)v.type) + " to bytecode");
	}
}

void saveValues(const std::vector<Value> &vals, std::ostream &os) {
	uint32_t n = (uint32_t)vals.size();
	os.write(reinterpret_cast<const char *>(&n), sizeof(n));
	for (const auto &e : vals)
		saveValue(e, os);
}

std::vector<Value> loadValues(std::istream &is) {
	uint32_t n = rdCount(is, 2, "element count");
	std::vector<Value> vals;
	vals.reserve(n);
	for (uint32_t i = 0; i < n; i++)
		vals.push_back(loadValue(is));
	return vals;
}

Value loadValue(std::istream &is) {
	DepthGuard depth;
	uint8_t typeByte = rdv<uint8_t>(is);
	bool litMark = (typeByte & 0x80) != 0;
	typeByte &= 0x7F;
	ValueType type = static_cast<ValueType>(typeByte);
	bool isConst = rdv<bool>(is);

	Value v;
	switch (type) {
	case ValueType::INT: {
		long long i = rdv<long long>(is);
		v = Value::Int(i);
		if (litMark) v.fw = 0x40;
		break;
	}
	case ValueType::FLOAT: {
		double d = rdv<double>(is);
		v = Value::Float(d);
		if (litMark) v.fw = 0x40;
		break;
	}
	case ValueType::FIXED: {
		uint8_t fk = rdv<uint8_t>(is) & 0x0F;
		long long bits = rdv<long long>(is);
		if (fk < 1 || fk > 10)
			corrupt("bad fixed-width kind");
		v = Value::Fixed(fk, bits);
		break;
	}
	case ValueType::BOOL: {
		bool b = rdv<bool>(is);
		v = Value::Bool(b);
		break;
	}
	case ValueType::STRING: {
		v = Value::String(loadString(is));
		break;
	}
	case ValueType::BYTES: {
		uint32_t n = rdCount(is, 1, "bytes longer than the file");
		std::vector<uint8_t> d(n);
		if (n) {
			is.read(reinterpret_cast<char *>(d.data()), n);
			if (is.gcount() != (std::streamsize)n)
				throw std::runtime_error("truncated bytes constant");
		}
		v = Value::Bytes(std::move(d));
		break;
	}
	case ValueType::FUNCTION: {
		FunctionObject *func = loadFunction(is);
		v.type = ValueType::FUNCTION;
		v.ref = std::shared_ptr<HeapObject>(func);
		break;
	}
	case ValueType::NOTYPE:
		v = Value::NoType();
		break;
	case ValueType::NONE:
		v = Value::None();
		break;
	case ValueType::OMIT_MARKER:
		v.type = ValueType::OMIT_MARKER;
		break;
	case ValueType::BIGINT: {
		bool neg = rdv<bool>(is);
		uint32_t n = rdCount(is, sizeof(uint32_t), "big integer size");
		std::vector<uint32_t> chunks(n);
		if (n)
			rd(is, chunks.data(), n * sizeof(uint32_t));
		v = Value::BigInt(chunks, neg);
		break;
	}
	case ValueType::LIST:
		v = Value::List(loadValues(is));
		break;
	case ValueType::TUPLE:
		v = Value::Tuple(loadValues(is));
		break;
	case ValueType::VECTOR:
		v = Value::Vector(loadValues(is));
		break;
	case ValueType::SET: {
		auto el = loadValues(is);
		v = Value::Set(ValueSet(el.rbegin(), el.rend())); // last to first, like OP_BUILD_SET
		break;
	}
	case ValueType::DICT: {
		auto flat = loadValues(is);
		ValueMap m;
		for (size_t i = flat.size() / 2 * 2; i >= 2; i -= 2) // last to first, like OP_BUILD_DICT; emplace keeps the last of a repeated key
			m.emplace(flat[i - 2], flat[i - 1]);
		v = Value::Dict(m);
		break;
	}
	default:
		throw std::runtime_error("corrupt or unsupported bytecode file (value type " + std::to_string((int)type) + ")");
	}
	v.isConst = isConst;
	return v;
}
