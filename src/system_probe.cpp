#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

#include "system_probe.hpp"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QMap>
#include <limits>
#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

namespace {
#ifdef _WIN32
constexpr double MiB = 1048576.0;

bool valid(DWORD status)
{
    return status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA;
}

void scalar(PDH_HCOUNTER counter, QJsonObject& values, const char* key, double scale)
{
    PDH_FMT_COUNTERVALUE v{};
    if (counter && PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &v)==ERROR_SUCCESS
        && valid(v.CStatus) && std::isfinite(v.doubleValue) && v.doubleValue>=0)
        values.insert(QLatin1String(key), v.doubleValue * scale);
}

template<typename F>
void instances(PDH_HCOUNTER counter, F visit)
{
    if (!counter) return;
    DWORD size=0, count=0;
    if (PdhGetFormattedCounterArrayW(counter,PDH_FMT_DOUBLE,&size,&count,nullptr)!=PDH_MORE_DATA
        || !size || size>16*1024*1024) return;
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> items(size/sizeof(PDH_FMT_COUNTERVALUE_ITEM_W)+1);
    if (PdhGetFormattedCounterArrayW(counter,PDH_FMT_DOUBLE,&size,&count,items.data())!=ERROR_SUCCESS) return;
    for (DWORD i=0;i<count;++i) {
        const auto& entry=items[i];
        const auto& v=entry.FmtValue;
        if (entry.szName && valid(v.CStatus) && std::isfinite(v.doubleValue) && v.doubleValue>=0)
            visit(QString::fromWCharArray(entry.szName),v.doubleValue);
    }
}

// Use the same interface for route selection and byte counters. Don't store its
// name, address or the gateway in any sample. A switch starts a new baseline.
struct Route {
    ULONG index=0;
    ULONG gateway=0;
    ULONG type=0;
    quint64 received=0, sent=0;
};

Route defaultInterface()
{
    MIB_IPFORWARD_TABLE2* routes=nullptr;
    if (GetIpForwardTable2(AF_INET,&routes)!=NO_ERROR) return {};
    Route result;
    quint64 best=std::numeric_limits<quint64>::max();
    for (ULONG i=0;i<routes->NumEntries;++i) {
        const auto& r=routes->Table[i];
        if (r.DestinationPrefix.PrefixLength || r.Loopback || !r.ValidLifetime) continue;
        MIB_IPINTERFACE_ROW ip{};
        InitializeIpInterfaceEntry(&ip);
        ip.Family=AF_INET;
        ip.InterfaceLuid=r.InterfaceLuid;
        if (GetIpInterfaceEntry(&ip)!=NO_ERROR || !ip.Connected) continue;
        const auto cost=quint64(ip.Metric)+r.Metric;
        if (cost>=best) continue;
        MIB_IF_ROW2 adapter{};
        adapter.InterfaceLuid=r.InterfaceLuid;
        if (GetIfEntry2(&adapter)!=NO_ERROR || adapter.OperStatus!=IfOperStatusUp) continue;
        best=cost;
        result={r.InterfaceIndex,r.NextHop.Ipv4.sin_addr.S_un.S_addr,adapter.Type,
                adapter.InOctets,adapter.OutOctets};
    }
    FreeMibTable(routes);
    return result;
}

bool privateGateway(ULONG address)
{
    const auto ip=ntohl(address);
    return (ip>>24)==10 || (ip>>20)==0xac1 || (ip>>16)==0xc0a8;
}

struct ProbeWindow {
    std::deque<bool> timeouts;
    void ping(ULONG gateway,QJsonObject& sample)
    {
        if (!privateGateway(gateway)) { sample.insert("gateway_state","unavailable"); return; }
        const auto handle=IcmpCreateFile();
        if (handle==INVALID_HANDLE_VALUE) { sample.insert("gateway_state","error"); return; }
        char payload[16]{};
        alignas(ICMP_ECHO_REPLY) unsigned char buffer[sizeof(ICMP_ECHO_REPLY)+sizeof(payload)+16]{};
        const auto count=IcmpSendEcho(handle,gateway,payload,sizeof(payload),nullptr,buffer,sizeof(buffer),
                                      SystemProbe::gatewayTimeoutMs);
        const auto* reply=reinterpret_cast<const ICMP_ECHO_REPLY*>(buffer);
        const DWORD status=count ? reply->Status : GetLastError();
        IcmpCloseHandle(handle);
        const bool ok=count && status==IP_SUCCESS && reply->Address==gateway;
        if (!ok && status!=IP_REQ_TIMED_OUT && status!=ERROR_TIMEOUT) {
            sample.insert("gateway_state","error");
            return;
        }
        sample.insert("gateway_state",!ok?"timeout":reply->RoundTripTime>=SystemProbe::slowGatewayMs?"slow":"ok");
        if (ok) sample.insert("gateway_ms",qint64(reply->RoundTripTime));
        timeouts.push_back(!ok);
        if (timeouts.size()>30) timeouts.pop_front();
        const auto lost=std::count(timeouts.begin(),timeouts.end(),true);
        sample.insert("gateway_probes",int(timeouts.size()));
        sample.insert("gateway_timeouts",int(lost));
        sample.insert("gateway_timeout_pct",100.0*lost/timeouts.size());
    }
};
#endif
} // namespace

struct SystemProbe::State {
#ifdef _WIN32
    PDH_HQUERY query=nullptr;
    PDH_HCOUNTER cpu=nullptr, engines=nullptr, reads=nullptr, writes=nullptr;
    Route prior;
    QElapsedTimer networkClock;
    ProbeWindow gateway;
    State()
    {
        if (PdhOpenQueryW(nullptr,0,&query)!=ERROR_SUCCESS) return;
        // Counters may be missing on some Windows images. Omit unsupported
        // values instead of treating an unavailable engine as idle.
        PdhAddEnglishCounterW(query,L"\\Processor(*)\\% Processor Time",0,&cpu);
        PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Utilization Percentage",0,&engines);
        PdhAddEnglishCounterW(query,L"\\LogicalDisk(D:)\\Disk Read Bytes/sec",0,&reads);
        PdhAddEnglishCounterW(query,L"\\LogicalDisk(D:)\\Disk Write Bytes/sec",0,&writes);
    }
    ~State() { if (query) PdhCloseQuery(query); }

    void counters(QJsonObject& sample)
    {
        if (!query || PdhCollectQueryData(query)!=ERROR_SUCCESS) return;
        scalar(reads,sample,"d_read_mib_s",1/MiB);
        scalar(writes,sample,"d_write_mib_s",1/MiB);
        QMap<int,double> cores;
        instances(cpu,[&](const QString& name,double busy){
            bool ok=false;
            const int index=name.toInt(&ok);
            if (ok && index>=0 && index<256) cores[index]=busy;
            else if (name.endsWith("Total",Qt::CaseInsensitive)) sample.insert("cpu_pct",busy);
        });
        if (!cores.isEmpty()) {
            QJsonArray values;
            double total=0;
            for (int i=0;i<=cores.lastKey();++i) {
                values.append(cores.contains(i)?QJsonValue(cores[i]):QJsonValue(QJsonValue::Null));
                total+=cores.value(i);
            }
            sample.insert("logical_cpu_pct",values);
            sample.insert("cpu_pct",total/cores.size());
        }
        // One PDH instance per process and engine. Sum processes sharing the
        // same physical engine, then show the busiest engine of each type.
        QMap<QString,double> busy;
        instances(engines,[&](const QString& name,double percent){
            const auto pos=name.indexOf("_luid_");
            if (pos<0) return;
            const auto id=name.sliced(pos).section(u'#',0,0).toLower();
            if (id.contains("_engtype_3d") || id.contains("_engtype_compute") || id.contains("_engtype_cuda"))
                busy[id]+=percent;
        });
        for (auto i=busy.cbegin();i!=busy.cend();++i) {
            const auto key=i.key().contains("_engtype_3d") ? QStringLiteral("engine_3d_pct") : QStringLiteral("engine_compute_pct");
            sample.insert(key,std::max(sample.value(key).toDouble(),std::min(i.value(),100.0)));
        }
    }

    void network(QJsonObject& sample,bool enabled)
    {
        const auto route=defaultInterface();
        const bool same=prior.index && route.index==prior.index && route.gateway==prior.gateway;
        const double elapsed=networkClock.isValid()?networkClock.nsecsElapsed()/1e9:0;
        networkClock.start();
        if (!same || !enabled) gateway.timeouts.clear();
        if (route.index) {
            sample.insert("network_type",route.type==IF_TYPE_IEEE80211?"wifi":
                          route.type==IF_TYPE_ETHERNET_CSMACD?"ethernet":"other");
            if (same && elapsed>0 && route.received>=prior.received && route.sent>=prior.sent) {
                sample.insert("rx_mbps",(route.received-prior.received)*8.0/1e6/elapsed);
                sample.insert("tx_mbps",(route.sent-prior.sent)*8.0/1e6/elapsed);
            }
        }
        prior=route;
        if (enabled && !same && route.index) sample.insert("gateway_state","warming");
        else if (enabled) gateway.ping(route.gateway,sample);
        else sample.insert("gateway_state","off");
    }
#endif
};

SystemProbe::SystemProbe() = default;
SystemProbe::~SystemProbe() = default;

QJsonObject SystemProbe::read(bool probeGateway)
{
    QJsonObject sample;
#ifdef _WIN32
    if (!state_) state_=std::make_unique<State>();
    state_->counters(sample);
    MEMORYSTATUSEX memory{};
    memory.dwLength=sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        sample.insert("ram_pct",int(memory.dwMemoryLoad));
        sample.insert("ram_free_gib",memory.ullAvailPhys/(1024*MiB));
    }
    ULARGE_INTEGER available{};
    if (GetDiskFreeSpaceExW(L"D:\\",&available,nullptr,nullptr))
        sample.insert("d_free_gib",available.QuadPart/(1024*MiB));
    state_->network(sample,probeGateway);
#else
    Q_UNUSED(probeGateway);
#endif
    return sample;
}
