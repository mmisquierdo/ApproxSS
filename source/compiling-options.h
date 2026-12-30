#ifndef COMPILING_OPTIONS_H
#define COMPILING_OPTIONS_H

constexpr size_t BYTE_SIZE = 8;

//USER-DEFINED START: just change true/false values, certain options are not compatible with others

#ifndef DEFAULT_FAULT_INJECTOR
	#define DEFAULT_FAULT_INJECTOR false
#endif

#ifndef GRANULAR_FAULT_INJECTOR
	#define GRANULAR_FAULT_INJECTOR (!DEFAULT_FAULT_INJECTOR && false)
#endif

#ifndef CUSTOM_FAULT_INJECTOR
	#define CUSTOM_FAULT_INJECTOR (!DEFAULT_FAULT_INJECTOR && !GRANULAR_FAULT_INJECTOR && true)
#endif

#ifndef LONG_TERM_BUFFER
	#define LONG_TERM_BUFFER true
#endif

#ifndef SHORT_TERM_BUFFER
	#define SHORT_TERM_BUFFER (!LONG_TERM_BUFFER && false)
#endif

#ifndef MULTIPLE_ACTIVE_BUFFERS
	#define MULTIPLE_ACTIVE_BUFFERS true
#endif

#ifndef MULTIPLE_BER_ELEMENT
	#define MULTIPLE_BER_ELEMENT ((CUSTOM_FAULT_INJECTOR || DEFAULT_FAULT_INJECTOR) && true)
#endif

#ifndef ENABLE_PASSIVE_INJECTION
	#define ENABLE_PASSIVE_INJECTION true
#endif

#ifndef LOG_FAULTS
	#define LOG_FAULTS false
#endif

#ifndef CAUTIOUS_LASTACCESSPERIOD_TAKEOVER
	#define CAUTIOUS_LASTACCESSPERIOD_TAKEOVER false
#endif

// false: fast check (start address in [base, end))
// true: cautious check (access interval [ea, ea + size) overlaps [base, end))
#ifndef CAUTIOUS_RANGE_CHECK
	#define CAUTIOUS_RANGE_CHECK false
#endif

#ifndef TARGET_RANGE_SLOTS
	#define TARGET_RANGE_SLOTS ((MULTIPLE_ACTIVE_BUFFERS) ? 2 : 1)
#endif
static_assert(TARGET_RANGE_SLOTS >= 1, "TARGET_RANGE_SLOTS must be at least 1");

constexpr size_t kStackCap = 8;
constexpr uint64_t kPreciseRefillWatermark = 64;
constexpr uint64_t kMaxArmBytes = 1ULL << 30;

#ifndef VECTOR_LOOKUP
	#define VECTOR_LOOKUP true
#endif

#ifndef MULTIGEN
	#define MULTIGEN true
#endif

#ifndef BUFFERS_LAYERED_COUNTER
	#define BUFFERS_LAYERED_COUNTER true
#endif

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef LSB_DROPPING //NOTE: BITS DROPPED ON WRITES ARE IRREVERSIBLE, EVEN AFTER REMOVAL, AS OTHER WRITE ERRORS
	#define LSB_DROPPING ((DEFAULT_FAULT_INJECTOR || CUSTOM_FAULT_INJECTOR) && true)
#endif

#if LSB_DROPPING
	#define IF_COMMA_LSBDROPPED(X) ,X
	#define IF_LSBDROPPED(X) X
	#define IF_LSBDROPPED_ELSE(X, Y) X
#else 
	#define IF_COMMA_LSBDROPPED(X)
	#define IF_LSBDROPPED(X) X
	#define IF_LSBDROPPED_ELSE(X, Y) Y
#endif
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef PIN_LOCKED
	#define PIN_LOCKED false
#endif

#if PIN_LOCKED
	#define IF_PIN_LOCKED(X) X
	#define IF_PIN_LOCKED_COMMA(X) X,
	#define IF_COMMA_PIN_LOCKED(X) ,X
#else
	#define IF_PIN_LOCKED(X)
	#define IF_PIN_LOCKED_COMMA(X)
	#define IF_COMMA_PIN_LOCKED(X)
#endif

#define IF_PIN_PRIVATE_LOCKED(X)

#if IF_COMMA_CAUTIOUS_RANGE_CHECK
	#define IF_COMMA_CAUTIOUS_RANGE_CHECK(X) ,X
#else
	#define IF_COMMA_CAUTIOUS_RANGE_CHECK(X)
#endif

#if BUFFERS_LAYERED_COUNTER
	#define IF_COMMA_BUFFER_LAYERED(X) ,X
#else
	#define IF_COMMA_BUFFER_LAYERED(X)
#endif

#if !PIN_LOCKED
	#define ENABLE_FAST_READ_SKIP 1
#else
	#define ENABLE_FAST_READ_SKIP 0
#endif

#if ENABLE_PASSIVE_INJECTION
	#define IF_COMMA_PASSIVE_INJECTION(...) , __VA_ARGS__
#else
	#define IF_COMMA_PASSIVE_INJECTION(...)
#endif

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////


//USER-DEFINED END

#if !DEFAULT_FAULT_INJECTOR && !GRANULAR_FAULT_INJECTOR && !CUSTOM_FAULT_INJECTOR
#	error "ApproxSS compilation error: no fault injector defined!"
#endif

#if !LONG_TERM_BUFFER && !SHORT_TERM_BUFFER
#	error "ApproxSS compilation error: no buffer term defined!"
#endif

//AUXILIARY DATA STRUCTURES
#include <string>
#include <array>
struct ErrorCategory {
	static constexpr size_t Read	= 0;
	static constexpr size_t Write	= 1;
	#if ENABLE_PASSIVE_INJECTION 
		static constexpr size_t Passive	= 2;
		static constexpr size_t Size	= 3;
	#else
		static constexpr size_t Size	= 2;
	#endif
};

const std::array<const std::string, 3> ErrorCategoryNames = {"Read", "Write", "Passive"};

struct AccessTypes {
	static constexpr size_t Read	= 0;
	static constexpr size_t Write	= 1;
	static constexpr size_t Size	= 2;
};

struct AccessPrecision {
	static constexpr size_t Precise		= 0;
	static constexpr size_t Approximate	= 1;
	static constexpr size_t Size		= 2;
};

const std::array<const std::string, AccessPrecision::Size> AccessPrecisionNames = {"Precise", "Approximate"};


const std::array<const std::string, AccessTypes::Size> AccessTypesNames = {"Read", "Write"};

enum class BufferMode : uint8_t {
	Active           = 0, // Active approximate buffer (legacy isPrecise = false)
	Precise          = 1, // Active precise buffer     (legacy isPrecise = true)
	Passive          = 2, // Passive-only buffer       (no memory-access instrumentation)
	ActiveAndPassive = 3, // Active approximate + passive
};

constexpr bool IsActiveMode(const BufferMode mode) noexcept {
	return mode == BufferMode::Active ||
	       mode == BufferMode::Precise ||
	       mode == BufferMode::ActiveAndPassive;
}

constexpr bool IsPreciseMode(const BufferMode mode) noexcept {
	return mode == BufferMode::Precise;
}

constexpr bool IsPassiveMode(const BufferMode mode) noexcept {
	return mode == BufferMode::Passive ||
	       mode == BufferMode::ActiveAndPassive;
}

#endif /* COMPILING_OPTIONS_H */