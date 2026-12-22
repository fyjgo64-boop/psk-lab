#pragma once

#include <QComboBox>
#include <algorithm>
#include <initializer_list>
#include <vector>

// Index order is shared by the packet, replay, course and BER controls.
enum class SymbolMode { cycle, track, frozen };

inline QComboBox* symbolModeBox(const QString& name,const QString& track)
{
    auto* box=new QComboBox;
    box->setObjectName(name);
    box->addItems({"连续演示",track,"单帧冻结"});
    box->setToolTip("连续演示按顺序扫完整帧。同步追踪定位最新接收结果。冻结后可逐点检查，收发继续。");
    return box;
}

// The demonstration clock only selects existing samples. Short training,
// feedback and guard intervals need enough screen time to be recognisable.
// Each phase visits its exact first and last sample, even for a long burst.
class SymbolCycle {
public:
    static constexpr int tickMs=32;
    void reset(int durationMs,std::initializer_list<int> lengths)
    {
        path_.clear();
        int count=0,total=0;
        for (int n:lengths) if (n>0) {++count;total+=n;}
        if (!total) return;
        const int ticks=std::max(durationMs/tickMs-3,count*4);
        const int minimum=std::min(10,ticks/(2*count));
        int first=0;
        for (const int n:lengths) {
            if (n<=0) continue;
            const int steps=minimum+qRound(double(ticks-count*minimum)*n/total);
            for (int i=0;i<steps;++i)
                path_.push_back(first+int(qint64(i)*(n-1)/(steps-1)));
            first+=n;
        }
        path_.insert(path_.end(),3,total-1); // Keep the exact tail visible before wrapping.
        index_=0;
    }
    int next()
    {
        if (path_.empty()) return 0;
        index_=(index_+1)%path_.size();
        return path_[index_];
    }
    bool atEnd() const {return !path_.empty() && index_+1==path_.size();}
    void seek(int position)
    {
        const auto it=std::upper_bound(path_.begin(),path_.end(),position);
        index_=it==path_.begin()?0:std::size_t(it-path_.begin()-1);
    }
private:
    std::vector<int> path_;
    std::size_t index_=0;
};
