/*
 * Brauprotokoll (auf dem Host testbar, test/safety_test.cpp):
 *
 *  - TempLog: Ringpuffer fester Größe für den Temperaturverlauf (Zeit + 0,1-K-Auflösung).
 *    Früher std::map<time_t,int8_t> mit bis zu 2000 Knoten (~80 KB Heap, ganzzahlig abgeschnitten)
 *    und die Data-Antwort enthielt beim ersten Abruf alles in einem Stück (mehrere 100 KB JSON).
 *    Jetzt ~19 KB fest reserviert, Ausgabe aufsteigend in Stücken.
 *  - EventLog: Ereignisse eines Suds (Start, Rastwechsel, Überzeit, Störungen, Hinweise …).
 *  - NotifyLog: ausgelöste Hinweise mit fortlaufender Nummer und Quittung (alle Geräte sehen
 *    denselben Stand, der Summer wiederholt bis zur Quittung).
 */
#ifndef _BREW_LOG_H_
#define _BREW_LOG_H_

#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

class TempLog
{
public:
    struct Point
    {
        uint32_t time;  // Unix-Sekunden
        int16_t tenths; // Temperatur * 10
    };

    explicit TempLog(size_t capacity = 2400) : cap(capacity) {}

    void reserve() { buf.reserve(cap); }

    void add(uint32_t time, float temp)
    {
        if (!std::isfinite(temp))
            return;
        Point p{time, (int16_t)std::lround(std::max(-3000.0f, std::min(3000.0f, temp * 10.0f)))};
        if (buf.size() < cap)
        {
            buf.push_back(p);
        }
        else
        {
            buf[head] = p;
            head = (head + 1) % cap;
        }
    }

    size_t size() const { return buf.size(); }
    bool empty() const { return buf.empty(); }

    // i-ter Eintrag in zeitlicher (Einfüge-)Reihenfolge
    const Point &at(size_t i) const { return buf[(head + i) % buf.size()]; }

    const Point *last() const { return buf.empty() ? nullptr : &at(buf.size() - 1); }

    void clear()
    {
        buf.clear();
        head = 0;
    }

    // Uhrsprung (z. B. erste SNTP-Synchronisation): alle Zeiten verschieben
    void shift(int64_t deltaSeconds)
    {
        for (auto &p : buf)
        {
            int64_t t = (int64_t)p.time + deltaSeconds;
            p.time = (uint32_t)std::max<int64_t>(0, t);
        }
    }

    // Ruft f(point) für Einträge mit time > after auf (aufsteigend), höchstens maxCount.
    // Liefert true, wenn damit alles ausgegeben wurde.
    template <typename F>
    bool forEachAfter(int64_t after, size_t maxCount, F f) const
    {
        size_t n = buf.size();
        // erster Eintrag nach "after" (Einträge sind zeitlich aufsteigend)
        size_t lo = 0, hi = n;
        while (lo < hi)
        {
            size_t mid = (lo + hi) / 2;
            if ((int64_t)at(mid).time <= after)
                lo = mid + 1;
            else
                hi = mid;
        }
        size_t emitted = 0;
        for (size_t i = lo; i < n; i++)
        {
            if (emitted >= maxCount)
                return false;
            f(at(i));
            emitted++;
        }
        return true;
    }

private:
    size_t cap;
    std::vector<Point> buf;
    size_t head = 0;
};

class EventLog
{
public:
    struct Event
    {
        uint32_t time;
        std::string type;
        std::string text;
    };

    explicit EventLog(size_t capacity = 150) : cap(capacity) {}

    void add(uint32_t time, const std::string &type, const std::string &text)
    {
        events.push_back(Event{time, type, text.substr(0, 120)});
        while (events.size() > cap)
            events.pop_front();
    }

    void clear() { events.clear(); }
    void shift(int64_t deltaSeconds)
    {
        for (auto &e : events)
            e.time = (uint32_t)std::max<int64_t>(0, (int64_t)e.time + deltaSeconds);
    }
    const std::deque<Event> &all() const { return events; }

private:
    size_t cap;
    std::deque<Event> events;
};

class NotifyLog
{
public:
    struct Entry
    {
        uint32_t seq;
        std::string kind; // notification, confirm, finished, fault
        std::string name;
        std::string message;
        uint32_t time;
        bool acked;
        bool buzzer; // Summer wiederholen, bis quittiert
    };

    explicit NotifyLog(size_t capacity = 20) : cap(capacity) {}

    uint32_t push(const std::string &kind, const std::string &name, const std::string &message, uint32_t time, bool buzzer = true)
    {
        uint32_t seq = ++lastSeq;
        entries.push_back(Entry{seq, kind, name.substr(0, 60), message.substr(0, 200), time, false, buzzer});
        while (entries.size() > cap)
        {
            // ältestes Element fällt heraus: gilt als quittiert, damit es nicht ewig wiederholt
            if (entries.front().seq > ackSeq && !entries.front().acked)
                entries.front().acked = true;
            entries.pop_front();
        }
        return seq;
    }

    // quittiert alles bis seq (einschließlich)
    void ack(uint32_t seq)
    {
        if (seq > lastSeq)
            seq = lastSeq;
        for (auto &e : entries)
            if (e.seq <= seq)
                e.acked = true;
        if (seq > ackSeq)
            ackSeq = seq;
    }

    // nur diesen einen Eintrag quittieren (ältere offene bleiben offen)
    void ackOne(uint32_t seq)
    {
        for (auto &e : entries)
            if (e.seq == seq)
                e.acked = true;
    }

    // ältester offener Eintrag (nullptr = keiner); withBuzzer: nur solche mit Summer
    const Entry *oldestOpen(bool withBuzzer = false) const
    {
        for (auto &e : entries)
            if (!e.acked && e.seq > ackSeq && (!withBuzzer || e.buzzer))
                return &e;
        return nullptr;
    }

    // neuester offener Eintrag mit time >= notBefore (nullptr = keiner)
    const Entry *newestOpen(bool withBuzzer, uint32_t notBefore) const
    {
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            if (!it->acked && it->seq > ackSeq && (!withBuzzer || it->buzzer) && it->time >= notBefore)
                return &*it;
        return nullptr;
    }

    uint32_t seq() const { return lastSeq; }
    uint32_t acked() const { return ackSeq; }
    const std::deque<Entry> &all() const { return entries; }

    void shift(int64_t deltaSeconds)
    {
        for (auto &e : entries)
            e.time = (uint32_t)std::max<int64_t>(0, (int64_t)e.time + deltaSeconds);
    }

private:
    size_t cap;
    std::deque<Entry> entries;
    uint32_t lastSeq = 0;
    uint32_t ackSeq = 0;
};

#endif
