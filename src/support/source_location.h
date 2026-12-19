#pragma once

#include <optional>
#include <string>

/** Provides shared diagnostics, source tracking, and compiler utilities. */
namespace sun::support {

/**
 * An owned source location or range shared by syntax, semantic analysis,
 * diagnostics, and code generation. End offsets are exclusive when present.
 */
struct SourceLocation {
  int line = 1;
  int column = 1;
  int offset = 0;  // Absolute byte position from start of source file
  std::optional<std::string> filePath = std::nullopt;

  // Optional end position for spanning tokens/expressions
  std::optional<int> endLine = std::nullopt;
  std::optional<int> endColumn = std::nullopt;
  std::optional<int> endOffset = std::nullopt;  // Exclusive byte offset

  /** Creates a source coordinate with its optional file path and byte offset.
   */
  SourceLocation() = default;

  /** Creates a source coordinate with its optional file path and byte offset.
   */
  SourceLocation(int l, int c, int o = 0,
                 std::optional<std::string> path = std::nullopt)
      : line(l), column(c), offset(o), filePath(std::move(path)) {}

  /** Records a known source file when source coordinates are unavailable. */
  static SourceLocation fileOnly(const std::string& path) {
    return SourceLocation(0, 0, 0, path);
  }

  /** Distinguishes source information from a default synthesized position. */
  bool hasSourceLocation() const {
    return filePath || endOffset || offset != 0 || line != 1 || column != 1;
  }

  /**
   * Set end position (for token/expression span)
   */
  void setEnd(int el, int ec) {
    endLine = el;
    endColumn = ec;
  }

  /** Sets the ending source coordinate of this span. */
  void setEnd(int el, int ec, int eo) {
    endLine = el;
    endColumn = ec;
    endOffset = eo;
  }

  /**
   * Check if this position has end info
   */
  bool hasEnd() const { return endLine.has_value() && endColumn.has_value(); }

  /**
   * Format as "file:line:column" or "line:column" if no file. A nonpositive
   * line denotes a known file without source coordinates and prints only it.
   */
  std::string toString() const {
    std::string result;
    if (filePath) {
      result = *filePath + ":";
    }
    if (line <= 0) {
      return filePath.value_or("");
    }
    result += std::to_string(line) + ":" + std::to_string(column);
    return result;
  }
};

}  // namespace sun::support
