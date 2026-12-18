#pragma once
#include <QtGlobal>
#include <array>
#include <deque>
#include <optional>

namespace ccv2 {
// Causal relative-phase evidence only. Values are unfiltered ADC codes.
class TdmDcTracker {
public:
    enum class State { Building, Unknown, Stable, Shifted };
    struct Result {
        State state = State::Building;
        qint64 windowFirst = -1, windowLast = -1, changeWindowFirst = -1;
        int usable = 0, voters = 0, support = 0, banks = 0;
        int offset = -1, delta = 0, segment = 0;
        bool newReference = false, rotation = false, anchorUpdated = false;
    };
    explicit TdmDcTracker(double frameRate);
    void discontinuity();
    std::optional<Result> add(const char *canonicalFrame, qint64 sourceFrame);
private:
    using Four = std::array<double,4>;
    using Pattern = std::array<Four,256>;
    struct Window { Pattern dc; qint64 first, last; };
    struct Anchor { Pattern dc{}; std::array<double,256> sep{}; std::array<bool,256> ok{}; };
    struct Vote { int shift=-1, usable=0, total=0, yes=0, banks=0; };
    Anchor anchor(int begin,int end) const;
    static Vote vote(const Anchor &,const Pattern &,const Anchor *valid=nullptr);
    Result classify();
    std::array<std::array<std::array<int,256>,4>,4> m_sum{};
    std::deque<Window> m_windows;
    Anchor m_anchor;
    int m_frames=0,m_segment=0,m_offset=0,m_candidate=-1,m_streak=0,m_unknown=0;
    int m_stableRun=0,m_localFrames=0,m_refreshFrames=0;
    qint64 m_first=-1,m_next=-1,m_candidateFirst=-1,m_priorLast=-1;
    bool m_ready=false;
};
}
