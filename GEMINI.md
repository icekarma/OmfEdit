# Coding Conventions & Agent Guidelines

This document defines the C++20 coding style, formatting conventions, build practices, and editing rules for this repository. Follow these conventions strictly in all new code and edits.

---

## 1. Agent Behavior & Editing Rules

* **Minimal, surgical diffs:** Do not reformat or restyle untouched code outside the scope of the requested change.
* **Preserve existing style:**
  * Never strip `const` from value parameters in function definitions (`.cpp` files).
  * Never replace `{ ... }` uniform initializations with `=` assignments unless there is a technical reason (e.g., `std::initializer_list` ambiguity).
  * Preserve column alignment in declarations, member initializer lists, and `switch` tables.
* **Clarify before guessing:** If a design requirement, edge case, or public API signature is ambiguous or underspecified, ask before implementing.
* **Verify builds:** When running build checks, ensure zero warnings at MSVC `/W4` (`/permissive-`) and GCC/Clang `-Wall -Wextra`.

---

## 2. Language Standard & Modern C++20 Idioms

* **Target standard:** ISO C++20 (`/std:c++20` on MSVC, `-std=gnu++20` or `-std=c++20` on Unix). Avoid compiler-specific extensions in source files so all code remains portable across MSVC, GCC, and Clang.
* **Header guards:** Use `#pragma once`.
* **Formatting:** Prefer `std::format( ... )` over `<sstream>` / `<iomanip>` stream manipulators.
* **Modern vocabulary types:**
  * Use `std::span<std::byte const>` / `std::vector<std::byte>` for raw binary data.
  * Pass `std::string_view` by value (`std::string_view const name`), not by `const&`.
  * Use `std::filesystem::path` for filesystem paths.
  * Use `std::optional`, `std::variant`, `std::ranges`, and C++20 `<concepts>` where appropriate.
* **Error handling:** Use exceptions (custom subclasses of `std::runtime_error`) unless an API explicitly calls for `std::optional` or a status enum.
* **Single-responsibility classes & `final`:** Mark concrete leaf classes `final` when they are not designed for further inheritance.

---

## 3. Naming Conventions

Do **not** use `snake_case` for project identifiers (only when interfacing with the C/C++ standard library or OS APIs).

| Entity | Convention | Examples |
| :--- | :--- | :--- |
| Namespaces | `UpperPascalCase` | `namespace Omf` |
| Classes, structs, enums, type aliases | `UpperPascalCase` | `OmfRecord`, `FixupTargetSpec`, `RecordType` |
| Enumerator values (`enum class`) | `UpperPascalCase` | `RecordType::Pubdef`, `DemangleStyle::Auto` |
| Public & protected methods / free functions | `UpperPascalCase` | `GetRawPayload( )`, `RenameSymbol( )` |
| Private methods | `_UpperPascalCase` | `_ParseSingleRecord( )`, `_EnsureAvailable( )` |
| Public struct fields, locals, parameters | `lowerCamelCase` | `fileOffset`, `moduleName`, `is32Bit` |
| Private & protected member variables | `_lowerCamelCase` | `_recordType`, `_isDirty`, `_rawPayloadCache` |
| Compile-time / local constants | `kUpperPascalCase` | `kMaxRecursionDepth`, `kSymHeader`, `kOps` |

* Always specify an explicit underlying type on `enum class` declarations (e.g., `std::uint8_t`).

---

## 4. `const` Placement & Qualifiers

* **Always use east-`const`:** Place `const` to the **right** of the type it modifies.
  * Good: `std::string_view const name`, `OmfRecord const& rec`, `std::span<std::byte const> const buffer`, `char const* const progName`
  * Avoid: `const std::string_view name`, `const OmfRecord& rec`, `const std::byte`
* **Attach `*` and `&` to the type:** `T* ptr`, `T const* ptr`, `T const& ref`.
* **Value parameters are `const`:** Mark unmodified value parameters `const` in both header declarations and `.cpp` definitions:
  ```cpp
  void SetDataOffset( std::uint32_t const offset ) noexcept;
  ```
* Use `noexcept` and `constexpr` wherever applicable.

---

## 5. Formatting, Whitespace & Braces

* **Indentation:** 4 spaces (no tabs in C++ source files; tabs only in `Makefile` recipes).
* **Namespace indentation:** Indent code inside `namespace Name { ... }` and anonymous `namespace { ... }` by 4 spaces, and label closing braces:
  ```cpp
  namespace Omf {
      ...
  } // namespace Omf

  namespace {
      ...
  } // anonymous namespace
  ```
* **Spaces inside parentheses:** Put a single space after `(` and before `)` in parameter lists, function calls, control-flow statements, casts, and grouped expressions. Empty parentheses contain a single space: `( )`.
  ```cpp
  if ( ( a == b ) && !vec.empty( ) ) {
      auto const count { static_cast<std::size_t>( obj.GetRecords( ).size( ) ) };
  }
  ```
  * Angle brackets `<T>` do **not** have interior spaces.
* **Explicit precedence parentheses:** Wrap sub-expressions in compound boolean and bitwise expressions:
  ```cpp
  if ( ( ch >= 'A' ) && ( ch <= 'Z' ) )
  ```
* **Brace placement:**
  * Functions, control flow (`if`/`else`/`for`/`while`/`switch`), `struct`s, and classes without base lists: opening `{` on the same line.
  * Always use braces `{ }` for `if` / `else` / `for` / `while` bodies (compact one-line `if ( cond ) { return x; }` is acceptable for dense lookup tables).
  * `enum class` with underlying type and `class` with base classes: colon directly after the name, underlying type / base list indented on the next line, opening `{` on its own line:
    ```cpp
    enum class RecordType:
        std::uint8_t
    {
        Theadr = 0x80,
        Lheadr = 0x82
    };

    class OmfHeaderRecord final:
        public OmfRecord
    {

    public:

        ...

    private:

        ...

    };
    ```
  * Surround `public:`, `protected:`, and `private:` labels with blank lines above and below.
* **Empty bodies:** Mark intentionally empty constructor/function bodies with `/*empty*/`:
  ```cpp
  OmfRecord::OmfRecord( RecordType const type ) noexcept:
      _recordType       { type },
      _isDirty          { true },
      _originalChecksum { 0    },
      _hadValidChecksum { true }
  {
      /*empty*/
  }
  ```
* **Section banners:** Separate major logical sections with comment banners:
  ```cpp
  //=========================================================================
  // Section Title
  //=========================================================================
  ```

---

## 6. Initialization, Loops & `#include` Ordering

* **Uniform brace initialization:** Prefer `{ ... }` over `=` for variable declarations and member initializers. Use `{ }` for default/zero initialization:
  ```cpp
  std::size_t       totalCount { };
  std::size_t const recordLen  { payloadLen + 1u };
  ```
* **Column alignment:** Align consecutive member initializers, struct member defaults, local variable declarations, and `switch` `case` arms where it improves readability.
* **`if` init-statements:** Use C++17/20 `if`-initializers for scoped casts and lookups:
  ```cpp
  if ( auto const* hdr { rec.As<Omf::OmfHeaderRecord>( ) }; hdr ) {
      ...
  }
  ```
* **Index loops:** Cache `.size( )` in the `for` init-statement. When nesting loops, use distinct bound variable names (e.g., `fileLimit`, `recLimit`) so MSVC `/W4` does not emit `C4456` (variable shadowing):
  ```cpp
  for ( std::size_t i { }, recLimit { records.size( ) }; i < recLimit; ++i ) {
      ...
  }
  ```
* **`#include` grouping and order:**
  1. The header file corresponding to a `.cpp` file should be the first `#include` in that `.cpp` file.
  2. Local project headers (`<omf/Omf.h>`, `<omf/OmfDemangle.h>`)
  3. Blank line
  4. C runtime library headers that do not have a C++ form; POSIX headers (`<assert.h>`, `<errno.h>`, `<stdio.h>`, `<stdlib.h>`), sorted alphabetically
  5. Blank line
  6. C standard library headers in C++ form (`<cctype>`, `<cstddef>`, `<cstdint>`, `<cstring>`), sorted alphabetically
  7. Blank line
  8. C++ standard library headers (`<algorithm>`, `<filesystem>`, `<format>`, ...), sorted alphabetically
  9. Blank line
 10. MFC / ATL headers (`<afx.h>`, `<atlbase.h>`, `<atlstr.h>`), sorted alphabetically (if using MFC or ATL)
 11. Blank line
 12. Windows headers (`<windows.h>`, `<winnt.h>`, `<dbghelp.h>`), sorted alphabetically (if not using MFC or ATL)
 13. Blank line

---

## 7. Cross-Platform (Win32 & Unix) Conventions

* **Preprocessor guards:**
  * Use `#if defined _WIN32` for Windows OS / Win32 API differences (covers both 32-bit `Win32` and 64-bit `x64`/`ARM64`).
  * Use `#if defined _MSC_VER` only for MSVC-compiler-specific pragmas or workarounds.
* **Binary I/O:** Always open binary streams with `std::ios::binary`.
* **`<cctype>` safety:** Always cast `char` to `unsigned char` before calling `std::isalnum`, `std::tolower`, `std::isdigit`, etc., to avoid MSVC Debug CRT assertion failures on high-bit bytes.
* **Windows headers:** Always build with `WIN32_LEAN_AND_MEAN` and `NOMINMAX` defined.
* **Windows filesystem edge cases:** Guard against reserved DOS device filenames (`CON`, `PRN`, `AUX`, `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`, case-insensitively even with extensions) and case-insensitive filename collisions when generating output files.
* **Build layout:**
  * Intermediate objects in `obj/`, libraries in `lib/`, executables in `bin/`.
  * Visual Studio 2026 uses `.slnx` solutions, `v145` platform toolset (`VCProjectVersion` `18.0`), `/W4`, `/permissive-`, `/utf-8`, `/Zc:__cplusplus`.
  * Prefer static libraries (`.lib`) over DLLs on Win32 for C++ libraries exposing STL types in their public headers.
  * Embed `win32.manifest` (`<longPathAware>`).
