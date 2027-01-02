/*
 *  This file contains an ISA-portable PIN tool for injecting memory faults.
 */

#include <stdio.h>
#include "pin.H"
#include <set>
#include <map>
#include <stack>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <unistd.h>
#include <iomanip>
#include <ctime>
#include <sstream>
#include "approximate-buffer.h"
//#include "approximate-buffer-map-record.h"
#include "approximate-buffer-array-record.h"
#include "configuration-input.h"
#include "compiling-options.h"

#include "approx-globals.h"
#include "thread-control.h"
#include "pintool-control.h"
#include "access-handler.h"
#include "target-instrumentation.h"
#include "layered-access.h"

namespace PintoolOutput {
	std::ofstream accessLog;
	std::ofstream energyConsumptionLog;

	void PrintEnabledOrDisabled(const char* const message, const bool enabled) {
		std::cout << "\t" << message << ": ";
		if (enabled) {
			std::cout << "Enabled";
		} else {
			std::cout << "Disabled";
		}
		std::cout << std::endl;
	}

	void PrintPintoolConfiguration() {
		std::cout << std::string(50, '#') << std::endl;

		std::cout << "APPROXSS CONFIGURATIONS:" << std::endl;
		std::cout << "\tFault Injector: " <<
		#if GRANULAR_FAULT_INJECTOR
			"Granular"
		#elif CUSTOM_FAULT_INJECTOR
			"Custom"
		#else
			"Default"
		#endif
		<< std::endl;

		std::cout << "\tApproximate Buffer Record: " <<
		#if SHORT_TERM_BUFFER
			"Map"
		#else
			"Array"
		#endif
		<< std::endl;

		PintoolOutput::PrintEnabledOrDisabled("Passive Injection", ENABLE_PASSIVE_INJECTION);
		PintoolOutput::PrintEnabledOrDisabled("Multiple Active Buffers", MULTIPLE_ACTIVE_BUFFERS);
		PintoolOutput::PrintEnabledOrDisabled("Multiple BER Element", MULTIPLE_BER_ELEMENT);
		PintoolOutput::PrintEnabledOrDisabled("Fault Logging", LOG_FAULTS);
		PintoolOutput::PrintEnabledOrDisabled("Least significant bits (LSB) dropping", LSB_DROPPING);
		PintoolOutput::PrintEnabledOrDisabled("Multithreading support: shared buffer list, thread-level control", PIN_LOCKED);
		std::cout << "\tTarget Range Slots: " << TARGET_RANGE_SLOTS << std::endl;
		PintoolOutput::PrintEnabledOrDisabled("Target Buffer Vector Lookup", VECTOR_LOOKUP);
		PintoolOutput::PrintEnabledOrDisabled("Target Buffer Layered Access Counting", BUFFERS_LAYERED_COUNTER);



		std::cout << std::string(50, '#') << std::endl;
	}

	void DeleteDataEstructures() {
		#if PIN_LOCKED
			PintoolControl::threadControlMap.clear();
		#endif

		//PintoolControl::g_mainThreadControl.clear();
		//PintoolControl::g_generalBuffers.clear();
		//TargetInstrumentation::g_markerRanges.clear();
		g_injectorConfigurations.clear();
	}

	std::string GenerateTimeDependentFileName(const std::string& suffix) {
		const std::time_t currentTime = std::time(nullptr);
		std::stringstream outputFilenameStream;
		outputFilenameStream << "ApproxSSOutputLog_" << std::put_time(std::localtime(&currentTime), "%Y:%m:%d:%H:%M:%S") << ':' << getpid() << '_' << suffix;
		return outputFilenameStream.str();
	}

	void CreateOutputLog(std::ofstream& outputFile, std::string outputFilename, const std::string& suffix) {
		if (outputFilename.empty()) {
			outputFilename = PintoolOutput::GenerateTimeDependentFileName(suffix);
		} else {
			if (outputFilename.back() == '/') {
				outputFilename += PintoolOutput::GenerateTimeDependentFileName(suffix);
			}
		}

		outputFile.open(outputFilename, std::ofstream::trunc);

		if (!outputFile) {
			std::cerr << "ApproxSS Error: Unable to create output file: \"" << outputFilename + "\"." << std::endl;
			PIN_ExitProcess(EXIT_FAILURE);
		}
	}

	VOID WriteDownLayeredAccesses(std::ofstream& outputLog, const LayeredAccess& layeredAccess, const std::string& header) {
		outputLog << '\n' << header << " {" << std::endl;
		outputLog << "\tSoftware Implementation Read/Written Bytes By Level {" << std::endl;
		AccessCounter totalCounter{0};
		totalCounter.fill(0);
		for (const auto& [hash, layerInfo] : layeredAccess) {
			const AccessCounter& accessLayer = layerInfo.first;
			const std::vector<int64_t>& layerLevels = layerInfo.second;

			const bool all_zeros = std::all_of(std::begin(accessLayer), std::end(accessLayer), [](const auto i){ return i == 0;});

			if (all_zeros) {
				continue;
			}

			outputLog << "\t\t" << StringifyLevels(layerLevels) << ": " << accessLayer[AccessTypes::Read] << " / " << accessLayer[AccessTypes::Write] << std::endl;

			for (size_t i = 0; i < accessLayer.size(); ++i) {
				totalCounter[i] += accessLayer[i];
			}
		}
		outputLog << "\t}\n";

		outputLog << "\n\tTotal Software Implementation Read/Written Bytes: " << totalCounter[AccessTypes::Read] << " / " << totalCounter[AccessTypes::Write] << std::endl;
		outputLog << "}\n";
	}

	VOID WriteAccessLog() {
		PintoolOutput::accessLog << "Total Injection Calls: " << g_injectionCalls << std::endl;

		std::array<uint64_t, ErrorCategory::Size> totalTargetInjections;
		std::fill_n(totalTargetInjections.data(), ErrorCategory::Size, 0);

		std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size> totalTargetAccessesBytes;
		std::fill_n(&(totalTargetAccessesBytes[0][0]), AccessPrecision::Size * AccessTypes::Size, 0);

		#if ENABLE_PASSIVE_INJECTION
			std::array<uint64_t, AccessPrecision::Size> totalTargetPassiveTime{};
		#endif

		for (const GeneralBufferTable::Slot* slot : PintoolControl::g_generalBuffers.SortedEntries()) {
			const auto& approxBuffer = slot->value;
			approxBuffer->WriteAccessLogToFile(
				PintoolOutput::accessLog,
				totalTargetAccessesBytes
				IF_COMMA_PASSIVE_INJECTION(totalTargetPassiveTime),
				totalTargetInjections);
		}

		uint64_t totalAccesses = 0;
		PintoolOutput::accessLog << std::endl;
		PintoolOutput::accessLog << "Instrumented Buffers Total {" << std::endl;
		for (size_t i = 0; i < AccessPrecision::Size; ++i) {
			for (size_t j = 0; j < AccessTypes::Size; ++j) {
				PintoolOutput::accessLog << "\tTotal Software Implementation " << AccessPrecisionNames[i] << " " << AccessTypesNames[j] << " Bytes: " << totalTargetAccessesBytes[i][j] << std::endl;
				totalAccesses += totalTargetAccessesBytes[i][j];
			}
		}

		PintoolOutput::accessLog << "\tTotal Software Implementation Accessed Bytes: " << totalAccesses << std::endl;

		#if ENABLE_PASSIVE_INJECTION
			uint64_t totalPassiveTime = 0;
			for (size_t i = 0; i < AccessPrecision::Size; ++i) {
				PintoolOutput::accessLog << "\tTotal " << AccessPrecisionNames[i] << " Passive Time: " << totalTargetPassiveTime[i] << std::endl;
				totalPassiveTime += totalTargetPassiveTime[i];
			}
			PintoolOutput::accessLog << "\tTotal Passive Time: " << totalPassiveTime << std::endl;
		#endif

		PintoolOutput::accessLog << "}" << std::endl;

		#if LOG_FAULTS
			uint64_t totalInjections = 0;
			PintoolOutput::accessLog << std::endl;

			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				std::string errorCat = ErrorCategoryNames[i];
				//StringHandling::toLower(errorCat);

				PintoolOutput::accessLog << "Total " << errorCat << " Errors Injected: " << totalTargetInjections[i] << std::endl;
				totalInjections += totalTargetInjections[i];
			}

			PintoolOutput::accessLog << "Total Errors Injected: " << (totalInjections) << std::endl;
		#endif

		if (!TargetInstrumentation::g_disableOverallMemCount) {
			LayeredAccess overallAccess;
			g_layerTrie.ExportOverallToMap(overallAccess);
			WriteDownLayeredAccesses(PintoolOutput::accessLog, overallAccess, "Overall Application Layered Access");
		}

		#if BUFFERS_LAYERED_COUNTER
			if (!TargetInstrumentation::g_disableTargetMemCount) {
				LayeredAccess targetAccess;
				g_layerTrie.ExportBuffersToMap(targetAccess);
				WriteDownLayeredAccesses(PintoolOutput::accessLog, targetAccess, "Instrumented Buffers Layered Access");
			}
		#endif

		PintoolOutput::accessLog.close();
	}

	VOID WriteEnergyLog() {
		std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> totalTargetEnergy;
		std::fill_n(totalTargetEnergy.data()->data(), ConsumptionType::Size * ErrorCategory::Size, 0);

		//PintoolOutput::energyConsumptionLog.setf(std::ios::fixed);
		//PintoolOutput::energyConsumptionLog.precision(2);

		for (const GeneralBufferTable::Slot* slot : PintoolControl::g_generalBuffers.SortedEntries()) {
			const auto& approxBuffer = slot->value;
			const int64_t configurationId = approxBuffer->GetConfigurationId();
			const ConsumptionProfileMap::const_iterator profileIt = g_consumptionProfiles.find(configurationId);

			if (profileIt == g_consumptionProfiles.cend()) {
				std::cerr << "ApproxSS Error: somehow, Consumption Profile not informed." << std::endl;
				PIN_ExitProcess(EXIT_FAILURE);
			}

			const ConsumptionProfile& respectiveConsumptionProfile = *(profileIt->second.get());

			approxBuffer->WriteEnergyLogToFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, respectiveConsumptionProfile);
		}

		PintoolOutput::energyConsumptionLog << std::endl << "Target Application Total Energy Consumption {" << std::endl;
		WriteEnergyConsumptionToLogFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, false, false, "\t");
		//WriteEnergyConsumptionSavingsToLogFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, false, false, "\t");
		PintoolOutput::energyConsumptionLog << "}" << std::endl;

		PintoolOutput::energyConsumptionLog.close();
	}

	VOID Fini(const INT32 code, VOID* v) {
		const bool trackOverall = !TargetInstrumentation::g_disableOverallMemCount;
		if (trackOverall) {
			g_layerTrie.FlushOverall(g_accessCounter);
		}
		#if BUFFERS_LAYERED_COUNTER
			const bool trackTarget = !TargetInstrumentation::g_disableTargetMemCount;
			if (trackTarget) {
				g_layerTrie.FlushBuffers(g_buffersAccessCounter);
			}
			if (trackOverall || trackTarget) {
				g_layerTrie.EndLevel();
			}
		#else
			if (trackOverall) {
				g_layerTrie.EndLevel();
			}
		#endif

		std::cout << "\nFinal Level: " << PintoolControl::g_mainThreadControl.m_level << std::endl; //" - "; //TODO: do this per thread later!!!
		std::cout << std::endl;

		std::cout << "ApproxSS Fini: " << PintoolControl::g_mainThreadControl.HowManyActiveBuffers() << " buffer(s) still active at Fini." << std::endl;

		if (PintoolControl::g_mainThreadControl.HasActiveBuffer()) {
			PintoolControl::g_mainThreadControl.PrintStillActiveBuffers();
		}

		#if ENABLE_PASSIVE_INJECTION
			std::cout << "ApproxSS Fini: " << PintoolControl::g_mainThreadControl.HowManyPassiveBuffers() << " buffer(s) still passive at Fini." << std::endl;

			if (PintoolControl::g_mainThreadControl.HasPassiveBuffer()) {
				PintoolControl::g_mainThreadControl.PrintStillPassiveBuffers();
			}
		#endif

		#if PIN_LOCKED
			for (const auto& [_, tdata] : PintoolControl::threadControlMap) {
				tdata->~ThreadControl();
			}
		#else
			//PintoolControl::g_mainThreadControl.~ThreadControl();
		#endif

		#if ENABLE_FAST_READ_SKIP
			FastReadSkip::SyncAndDisarmAll();
		#endif

		PintoolOutput::WriteAccessLog();

		if (!g_consumptionProfiles.empty()) {
			PintoolOutput::WriteEnergyLog();
		}

		PintoolOutput::DeleteDataEstructures();

		#if ENABLE_READ_THEN_STATS
			auto pct = [](uint64_t num, uint64_t den) -> double {
				return den ? (100.0 * static_cast<double>(num) / static_cast<double>(den)) : 0.0;
			};

			const uint64_t totalThen     = g_readStats.simdCalls + g_readStats.scalarCalls;
			const uint64_t totalNullptr  = g_readStats.simdNullptr + g_readStats.scalarNullptr;
			const uint64_t simdValid     = g_readStats.simdCalls - g_readStats.simdNullptr;
			const uint64_t scalarValid   = g_readStats.scalarCalls - g_readStats.scalarNullptr;
			const uint64_t tryArmTotal   = g_readStats.tryArmDirty + g_readStats.tryArmZeroBudget + g_readStats.tryArmArmed;

			const uint64_t simdAccounted =
				g_readStats.simdPrecise +
				g_readStats.simdNotInjecting +
				g_readStats.simdDirtyOverlap +
				g_readStats.simdDirtyNoOverlap +
				g_readStats.simdClean;
			const uint64_t simdOther = (simdValid >= simdAccounted) ? (simdValid - simdAccounted) : 0;
			const uint64_t scalarNonPrecise = (scalarValid >= g_readStats.scalarPrecise) ? (scalarValid - g_readStats.scalarPrecise) : 0;

			std::printf(
				"\n=== Read Then-Bridge Stats ===\n"
				"Total Read Then calls : %llu (SIMD: %llu [%.1f%%], Scalar: %llu [%.1f%%])\n"
				"  nullptr misses      : %llu [%.1f%% of total] (SIMD: %llu, Scalar: %llu)\n"
				"    by active [0/1/2/3+]: %llu / %llu / %llu / %llu\n"
				"  SIMD valid hits     : %llu\n"
				"    by active [0/1/2/3+]: %llu / %llu / %llu / %llu\n"
				"    precise buffer    : %llu [%.1f%% of SIMD valid]\n"
				"    not injecting     : %llu [%.1f%% of SIMD valid]\n"
				"    dirty (overlap)   : %llu [%.1f%% of SIMD valid]\n"
				"    dirty (no overlap): %llu [%.1f%% of SIMD valid]\n"
				"    clean             : %llu [%.1f%% of SIMD valid]\n"
				"    other/unaccounted : %llu [%.1f%% of SIMD valid]\n"
				"  Scalar valid hits   : %llu\n"
				"    by active [0/1/2/3+]: %llu / %llu / %llu / %llu\n"
				"    precise buffer    : %llu [%.1f%% of Scalar valid]\n"
				"    approx / other    : %llu [%.1f%% of Scalar valid]\n"
				"TryArmFastReadSkip    : %llu\n"
				"  armed               : %llu [%.1f%%]\n"
				"  skipped (dirty)     : %llu [%.1f%%]\n"
				"  skipped (0 budget)  : %llu [%.1f%%]\n"
				"add_approx calls      : %llu (max active: %zu)\n"
				"  active after add [0/1/2/3+]: %llu / %llu / %llu / %llu\n"
				"==============================\n",
				(unsigned long long)totalThen,
				(unsigned long long)g_readStats.simdCalls,        pct(g_readStats.simdCalls, totalThen),
				(unsigned long long)g_readStats.scalarCalls,      pct(g_readStats.scalarCalls, totalThen),
				(unsigned long long)totalNullptr,                 pct(totalNullptr, totalThen),
				(unsigned long long)g_readStats.simdNullptr,
				(unsigned long long)g_readStats.scalarNullptr,
				(unsigned long long)g_readStats.nullptrByActive[0],
				(unsigned long long)g_readStats.nullptrByActive[1],
				(unsigned long long)g_readStats.nullptrByActive[2],
				(unsigned long long)g_readStats.nullptrByActive[3],
				(unsigned long long)simdValid,
				(unsigned long long)g_readStats.simdHitByActive[0],
				(unsigned long long)g_readStats.simdHitByActive[1],
				(unsigned long long)g_readStats.simdHitByActive[2],
				(unsigned long long)g_readStats.simdHitByActive[3],
				(unsigned long long)g_readStats.simdPrecise,        pct(g_readStats.simdPrecise, simdValid),
				(unsigned long long)g_readStats.simdNotInjecting,   pct(g_readStats.simdNotInjecting, simdValid),
				(unsigned long long)g_readStats.simdDirtyOverlap,   pct(g_readStats.simdDirtyOverlap, simdValid),
				(unsigned long long)g_readStats.simdDirtyNoOverlap, pct(g_readStats.simdDirtyNoOverlap, simdValid),
				(unsigned long long)g_readStats.simdClean,          pct(g_readStats.simdClean, simdValid),
				(unsigned long long)simdOther,                      pct(simdOther, simdValid),
				(unsigned long long)scalarValid,
				(unsigned long long)g_readStats.scalarHitByActive[0],
				(unsigned long long)g_readStats.scalarHitByActive[1],
				(unsigned long long)g_readStats.scalarHitByActive[2],
				(unsigned long long)g_readStats.scalarHitByActive[3],
				(unsigned long long)g_readStats.scalarPrecise,      pct(g_readStats.scalarPrecise, scalarValid),
				(unsigned long long)scalarNonPrecise,               pct(scalarNonPrecise, scalarValid),
				(unsigned long long)tryArmTotal,
				(unsigned long long)g_readStats.tryArmArmed,        pct(g_readStats.tryArmArmed, tryArmTotal),
				(unsigned long long)g_readStats.tryArmDirty,        pct(g_readStats.tryArmDirty, tryArmTotal),
				(unsigned long long)g_readStats.tryArmZeroBudget,   pct(g_readStats.tryArmZeroBudget, tryArmTotal),
				(unsigned long long)g_readStats.addApproxCalls,
				g_readStats.maxActiveBuffers,
				(unsigned long long)g_readStats.addByActive[0],
				(unsigned long long)g_readStats.addByActive[1],
				(unsigned long long)g_readStats.addByActive[2],
				(unsigned long long)g_readStats.addByActive[3]);
		#endif
	}
}

/* ==================================================================== */
/* Print Help Message													*/
/* ==================================================================== */
   
INT32 Usage() {
	PIN_ERROR("This ApproxSS injects memory faults at addresses registered by calling add_approx()\n" 
			  + KNOB_BASE::StringKnobSummary() + "\n");
	return -1;
}

/* ==================================================================== */
/* Commandline Switches 												*/
/* ==================================================================== */

KNOB<std::string> 	InjectorConfigurationFile(	KNOB_MODE_WRITEONCE, "pintool", "cfg", 	"", "specify the error injector configuration file");
KNOB<std::string> 	EnergyProfileFile(			KNOB_MODE_WRITEONCE, "pintool", "pfl", 	"", "specify the energy consumption profile");
KNOB<std::string> 	AccessOutputFile(			KNOB_MODE_WRITEONCE, "pintool", "aof", 	"", "specify the memory access output log");
KNOB<std::string> 	EnergyConsumptionOutputFile(KNOB_MODE_WRITEONCE, "pintool", "cof", 	"", "specify the energy consumpion output log");
KNOB<UINT32>	 	RNGSeed(					KNOB_MODE_WRITEONCE, "pintool", "seed", decstr(std::numeric_limits<UINT32>::max()), "specify the initial (pseudo)random number generation seed (unsigned int)");
KNOB<BOOL> 		  	KnobSkipNonHeapChecks(		KNOB_MODE_WRITEONCE, "pintool", "skip_non_heap_checks", "0", "Skip target-range instrumentation on stack (RSP) and RIP-relative operands, while keeping byte counts exact. For reap buffers only, otherwise approximation may be incomplete.");
KNOB<BOOL> 			KnobDisableOverallMemCount(	KNOB_MODE_WRITEONCE, "pintool", "disable_overall_mem_count", "0", "Disable total read/write byte counting in Trace");
KNOB<BOOL> 			KnobDisableTargetMemCount(	KNOB_MODE_WRITEONCE, "pintool", "disable_target_mem_count", "0", "Disable read/write byte counting from approximated target buffers");
KNOB<BOOL> 		KnobDisableWriteInstrumentation(KNOB_MODE_WRITEONCE, "pintool", "disable_ALL_write_instrumentation", "0",  "Skip ALL memory write instrumentation. For read-only approx buffers: may result in data loss if the target application performs a write during approximation period!");

/* ==================================================================== */
/* Main																	*/
/* ==================================================================== */

int main(const int argc, char* argv[]) {
	// Initialize symbol table code, needed for rtn instrumentation

	PIN_InitSymbols();
	if (PIN_Init(argc, argv)) return Usage();

	// Initialize ApproxSS access tracking structures
	g_layerTrie.StartLevel(-1);

	PintoolControl::g_generalBuffers.Reserve();

	// Etc
	srand((unsigned)getpid() * (unsigned)time(0));

	const uint64_t starting_seed = (RNGSeed.Value() == std::numeric_limits<UINT32>::max()) ? std::random_device{}() : RNGSeed.Value();

	TargetInstrumentation::g_skipNonHeapChecks		= KnobSkipNonHeapChecks.Value();
	TargetInstrumentation::g_disableOverallMemCount	= KnobDisableOverallMemCount.Value();
	TargetInstrumentation::g_disableTargetMemCount	= KnobDisableTargetMemCount.Value();
	TargetInstrumentation::g_disableALLWriteInstrumentation = KnobDisableWriteInstrumentation.Value();

	std::cout << std::string(50, '#') << std::endl;
	std::cout << "ApproxSS initial seed: " << starting_seed << std::endl;
	
	FaultInjector::generator[0] = std::default_random_engine{static_cast<uint32_t>(starting_seed)}; //TODO: fix this?
	
	std::uniform_int_distribution<unsigned int> dist(std::numeric_limits<unsigned int>::min(), std::numeric_limits<unsigned int>::max());

	for (size_t i = 1; i < FaultInjector::genSize; ++i) {
		FaultInjector::generator[i] = std::default_random_engine{dist(FaultInjector::generator[0])};
	}

	CustomInjector::FastRng64::SeedFastRng(starting_seed);

	PintoolOutput::PrintPintoolConfiguration();
	PintoolInput::ProcessInjectorConfiguration(InjectorConfigurationFile.Value());
	PintoolOutput::CreateOutputLog(PintoolOutput::accessLog, AccessOutputFile.Value(), "access.log");

	PintoolInput::ProcessEnergyProfile(EnergyProfileFile.Value());

	if (!g_consumptionProfiles.empty()) {
		PintoolOutput::CreateOutputLog(PintoolOutput::energyConsumptionLog, EnergyConsumptionOutputFile.Value(), "energyConsumpion.log");
	}

	// Register Routine to be called to instrument rtn
	RTN_AddInstrumentFunction(TargetInstrumentation::Routine, nullptr);

	// Obtain a key for TLS storage.
	#if PIN_LOCKED
		g_tlsKey = PIN_CreateThreadDataKey(nullptr);
		if (g_tlsKey == INVALID_TLS_KEY)    {
			std::cerr << "Pin Error: number of already allocated keys reached the MAX_CLIENT_TLS_KEYS limit" << std::endl;
			PIN_ExitProcess(EXIT_FAILURE);
		}

		// Register ThreadStart to be called when a thread starts.
		PIN_AddThreadStartFunction(PintoolControl::ThreadStart, nullptr);
	
		// Register Fini to be called when thread exits.
		PIN_AddThreadFiniFunction(PintoolControl::ThreadFini, nullptr);
	#endif

	#if !PIN_LOCKED
		TargetInstrumentation::g_versionReg = PIN_ClaimToolRegister();
		if (!REG_valid(TargetInstrumentation::g_versionReg)) {
			std::cerr << "ApproxSS: failed to claim Pin tool register for trace versioning.\n";
			return 1;
		}
	#endif

	//INS_AddInstrumentFunction(TargetInstrumentation::Instruction, nullptr);
	TRACE_AddInstrumentFunction(TargetInstrumentation::Trace, nullptr);

	PIN_AddFiniFunction(PintoolOutput::Fini, nullptr);

	// Never returns
	PIN_StartProgram();
	
	return 0;
}
