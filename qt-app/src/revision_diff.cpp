#include "revisions.h"

#include <QStringView>
#include <algorithm>
#include <vector>

namespace revisions {
namespace {
constexpr qsizetype kMaxDiffInputChars = 2 * 1024 * 1024;
constexpr int kMaxSplitLines = 20000;
constexpr int kMaxDiffSpan = 8000;
constexpr int kMaxMyersDistance = 600;
constexpr int kMaxOutputLines = 4000;
constexpr int kFoldContextLines = 3;

// Borrow the input until the output has been folded. Only displayed lines
// become owning strings, and no view escapes computeDiff.
using Lines = QVector<QStringView>;
int scanLines(QStringView text, Lines* lines = nullptr, int limit = 0) {
  int count = 0;
  for (qsizetype start = 0; start < text.size();) {
    if (lines && count == limit) return count + 1;
    qsizetype end = start;
    while (end < text.size() && text[end] != u'\n' && text[end] != u'\r') ++end;
    if (lines) lines->append(text.sliced(start, end - start));
    ++count;
    if (end == text.size()) break;
    start = end + 1;
    if (text[end] == u'\r' && start < text.size() && text[start] == u'\n') ++start;
  }
  return count;
}

// One-based indexes; a missing side is zero. (0, 0) marks a folded gap.
struct Row {
  int before, after;
  bool changed() const { return !before || !after; }
};

// A trace row stores the furthest x on diagonals -d, -d+2, ..., d.
// Forward search and backtracking must make the same choice on ties.
struct Step {
  int x;
  bool down;
};
Step previousStep(const std::vector<int>& prev, int d, int k, int n, int m) {
  const int index = (k + d) / 2;
  const int down = k < d ? prev[index] : -1;
  const int right = k > -d ? prev[index - 1] : -1;
  const bool canRight = right >= 0 && right < n;
  if (down >= 0 && down - k <= m && (!canRight || right < down)) return {down, true};
  return {canRight ? right + 1 : -1, false};
}

bool myersBounded(const Lines& a, const Lines& b, int prefix, int n, int m, QVector<Row>& rows) {
  if (!n || !m) {
    for (int i = 1; i <= n; ++i) rows.append(Row{prefix + i, 0});
    for (int j = 1; j <= m; ++j) rows.append(Row{0, prefix + j});
    return true;
  }
  if (qAbs(n - m) > kMaxMyersDistance) return false;
  // The common prefix was already removed, so the initial snake is empty.
  std::vector<std::vector<int>> trace{{0}};
  const int limit = qMin(kMaxMyersDistance, n + m);
  int distance = 0;
  for (int d = 1; d <= limit && !distance; ++d) {
    std::vector<int> current(d + 1, -1);
    for (int k = -d; k <= d; k += 2) {
      int x = previousStep(trace.back(), d, k, n, m).x;
      if (x < 0) continue;
      int y = x - k;
      while (x < n && y < m && a[prefix + x] == b[prefix + y]) {
        ++x;
        ++y;
      }
      current[(k + d) / 2] = x;
      if (x == n && y == m) {
        distance = d;
        break;
      }
    }
    if (!distance) trace.push_back(std::move(current));
  }
  if (!distance) return false;

  int x = n, y = m;
  for (int d = distance; d > 0; --d) {
    const Step step = previousStep(trace[d - 1], d, x - y, n, m);
    if (step.x < 0) return false;
    while (x > step.x) {
      rows.append(Row{prefix + x, prefix + y});
      --x;
      --y;
    }
    if (step.down) rows.append(Row{0, prefix + y--});
    else rows.append(Row{prefix + x--, 0});
  }
  std::reverse(rows.begin(), rows.end());
  return x == 0 && y == 0;
}

struct Comparison {
  Lines a, b;
  DiffResult result;

  void emitRow(Row row) {
    using Kind = DiffLine::Kind;
    if (!row.before && !row.after) {
      result.lines.append(DiffLine{Kind::Context, 0, 0, QStringLiteral("...")});
      return;
    }
    const auto kind = !row.before ? Kind::Added : !row.after ? Kind::Removed : Kind::Context;
    const auto text = row.before ? a[row.before - 1] : b[row.after - 1];
    result.lines.append(DiffLine{kind, row.before, row.after, text.toString()});
  }

  void unchanged(bool capped) {
    const int count = qMin(int(a.size()), kMaxOutputLines);
    result.lines.reserve(count + 1);
    for (int i = 1; i <= count; ++i) emitRow({i, i});
    result.truncated = capped || count < a.size();
    if (result.truncated) emitRow({0, 0});
  }

  void degraded(int prefix, int suffix) {
    result.truncated = true;
    const int n = int(a.size()) - prefix - suffix;
    const int m = int(b.size()) - prefix - suffix;
    result.removed = n;
    result.added = m;
    if (prefix > kFoldContextLines) emitRow({0, 0});
    for (int i = qMax(0, prefix - kFoldContextLines) + 1; i <= prefix; ++i) emitRow({i, i});

    const int budget = kMaxOutputLines - int(result.lines.size()) - kFoldContextLines - 2;
    const int added = qMin(m, budget - qMin(n, budget / 2));
    const int removed = qMin(n, budget - added);
    for (int i = 1; i <= removed; ++i) emitRow({prefix + i, 0});
    if (removed < n) emitRow({0, 0});
    for (int i = 1; i <= added; ++i) emitRow({0, prefix + i});
    if (added < m) emitRow({0, 0});
    for (int i = 1; i <= qMin(suffix, kFoldContextLines); ++i)
      emitRow({prefix + n + i, prefix + m + i});
    if (suffix > kFoldContextLines) emitRow({0, 0});
  }

  void exact(int prefix, const QVector<Row>& middle, int suffix) {
    const int end = prefix + int(middle.size());
    const int total = end + suffix;
    const bool fold = total > kMaxOutputLines;
    result.lines.reserve(qMin(total, kMaxOutputLines));
    int last = -1;
    const auto output = [&](int i) {
      if (i < prefix) emitRow({i + 1, i + 1});
      else if (i < end) emitRow(middle[i - prefix]);
      else emitRow({int(a.size()) - total + i + 1, int(b.size()) - total + i + 1});
    };
    // Emit each changed line and its context once, including overlapping ranges.
    for (int j = 0; j < middle.size(); ++j) {
      if (!middle[j].changed()) continue;
      if (middle[j].before) ++result.removed;
      else ++result.added;
      if (!fold || result.truncated) continue;
      const int first = qMax(last + 1, prefix + j - kFoldContextLines);
      if (first > last + 1 && result.lines.size() < kMaxOutputLines) emitRow({0, 0});
      last = qMin(total - 1, prefix + j + kFoldContextLines);
      for (int i = first; i <= last; ++i) {
        if (result.lines.size() >= kMaxOutputLines) {
          result.truncated = true;
          break;
        }
        output(i);
      }
    }
    if (!fold) {
      for (int i = 0; i < total; ++i) output(i);
    } else if (last < total - 1 && result.lines.size() < kMaxOutputLines) {
      emitRow({0, 0});
    }
  }

  void compare(QStringView before, QStringView after) {
    const bool oversized = qMax(before.size(), after.size()) > kMaxDiffInputChars;
    result.identical = before == after;
    const int limit = oversized || result.identical ? kMaxOutputLines : kMaxSplitLines;
    const auto sample = [=](QStringView text, Lines& lines) {
      if (oversized) text = text.left(kMaxDiffInputChars / 4);
      return scanLines(text, &lines, limit) > limit;
    };
    const bool cappedA = sample(before, a);
    if (result.identical) return unchanged(oversized || cappedA);
    const bool cappedB = sample(after, b);
    const bool partial = oversized || cappedA || cappedB;
    // A sampled last line may be incomplete and cannot prove a match.
    const int bound = int(qMin(a.size(), b.size())) - (partial ? 1 : 0);
    int prefix = 0;
    while (prefix < bound && a[prefix] == b[prefix]) ++prefix;
    if (partial) {
      degraded(prefix, 0);
      result.removed = scanLines(before) - prefix;
      result.added = scanLines(after) - prefix;
      return;
    }
    int suffix = 0;
    while (suffix < bound - prefix && a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) ++suffix;
    const int n = int(a.size()) - prefix - suffix;
    const int m = int(b.size()) - prefix - suffix;
    if (!n && !m) {
      result.lineEndingOnly = true;
      return unchanged(false);
    }
    QVector<Row> middle;
    if (n + m > kMaxDiffSpan || !myersBounded(a, b, prefix, n, m, middle)) return degraded(prefix, suffix);
    exact(prefix, middle, suffix);
  }
};
}  // namespace

int countLinesFast(const QString& text) { return scanLines(text); }

DiffResult computeDiff(const QString& before, const QString& after) {
  Comparison comparison;
  comparison.compare(before, after);
  return std::move(comparison.result);
}
}  // namespace revisions
