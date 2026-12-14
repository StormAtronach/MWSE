#pragma once

namespace NI {
	// Locked count writes at the engine's inlined NiRefObject count changes: each site becomes a jump to a stub that
	// does the same work with a lock prefix. Two groups: the pattern sites, whose stubs come from the forms below, and
	// the exact sites, whose bytes are matched exactly and whose stubs are fixed. Each group locks all of its
	// sites or none of them.
	struct RefCountLocks {
		struct Site {
			DWORD address;
			unsigned int length;
			const char* function;
			const char* slot;
		};

		static constexpr size_t EXACT_MAX_LENGTH = 20;
		static constexpr size_t EXACT_MAX_BODY = 27;

		// The stub of an exact site is `body`, then a jump to the end of the site plus `exitDelta`. The address comes
		// first, so that the DLL holds it as an aligned value. The exit is a distance, not an address.
		struct ExactSite {
			DWORD address;
			unsigned int length;
			unsigned int exitDelta;
			BYTE expected[EXACT_MAX_LENGTH];
			unsigned int bodyLength;
			BYTE body[EXACT_MAX_BODY];
			const char* function;
		};

		// What an exact site holds: the game's bytes, MGE XE's texture upload patch (0x6BFD3B only), or other bytes.
		enum class ExactState { Game, TextureUploadPatch, Other };

		// The code of one stub, and the number of site bytes it stands for (0: the bytes match no form).
		struct Stub {
			static constexpr size_t MAX_SIZE = 32;

			unsigned int siteLength = 0;
			unsigned int size = 0;
			BYTE code[MAX_SIZE] = {};

			void append(std::initializer_list<BYTE> bytes);
			void appendRelative(DWORD stubAddress, DWORD target);
		};

		static constexpr size_t PATTERN_SITE_COUNT = 41;
		static constexpr size_t EXACT_SITE_COUNT = 16;
		static constexpr size_t SITE_COUNT = PATTERN_SITE_COUNT + EXACT_SITE_COUNT;
		static constexpr size_t READ_LENGTH = 16;
		static constexpr DWORD TEXTURE_UPLOAD_SITE = 0x6BFD3B;

		static const Site sites[PATTERN_SITE_COUNT];
		static const ExactSite exactSites[EXACT_SITE_COUNT];

		// Checks the bytes of every site of each group, then locks all sites of the group, or none. Returns the number of
		// sites locked.
		static size_t install();

		// The stub for the site at siteAddress whose first READ_LENGTH bytes are siteBytes, placed at stubAddress.
		static Stub buildStub(DWORD siteAddress, const BYTE* siteBytes, DWORD stubAddress);

		// The stub of an exact site, placed at stubAddress.
		static Stub buildExactStub(const ExactSite& site, DWORD stubAddress);

		// What the bytes of an exact site hold.
		static ExactState exactState(const ExactSite& site, const BYTE* bytes);

		// True when bytes holds one of the two forms of MGE XE's texture upload patch: a call of an address of MGE XE.
		static bool holdsTextureUploadPatch(const BYTE* bytes);

	private:
		static bool buildIncrementOrDecrement(DWORD siteAddress, const BYTE* siteBytes, DWORD stubAddress, Stub& stub);
		static bool buildPlainRelease(const BYTE* siteBytes, Stub& stub);
		static bool buildStoreThenIncrement(const BYTE* siteBytes, Stub& stub);
		static bool buildInterleavedRelease(const BYTE* siteBytes, Stub& stub);

		// The first site of a group whose bytes are not the game's, or nullptr.
		static const Site* firstRefusedPatternSite();
		static const ExactSite* firstRefusedExactSite();

		static void logRefusal(const char* group, DWORD address, unsigned int length, const char* what);
	};
}
