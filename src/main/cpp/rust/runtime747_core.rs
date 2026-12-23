#![allow(dead_code)]

use std::sync::{Mutex, OnceLock};

pub mod base {
    pub mod ticket {
        #[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug, Default)]
        pub struct Ticket(pub u64);

        impl Ticket {
            pub fn next(&mut self) -> Ticket {
                self.0 += 1;
                *self
            }
            pub fn is_none(&self) -> bool {
                self.0 == 0
            }
        }
    }

    pub mod lock {
        use std::ops::{Deref, DerefMut};
        use std::sync::{Mutex, MutexGuard};

        pub struct Locked<T> {
            inner: Mutex<T>,
        }

        impl<T> Locked<T> {
            pub fn new(value: T) -> Locked<T> {
                Locked { inner: Mutex::new(value) }
            }
            pub fn wait(&self) -> Guard<'_, T> {
                Guard { inner: self.inner.lock().unwrap_or_else(|e| e.into_inner()) }
            }
        }

        impl<T: Default> Default for Locked<T> {
            fn default() -> Locked<T> {
                Locked::new(T::default())
            }
        }

        pub struct Guard<'a, T> {
            inner: MutexGuard<'a, T>,
        }

        impl<'a, T> Deref for Guard<'a, T> {
            type Target = T;
            fn deref(&self) -> &T {
                &self.inner
            }
        }

        impl<'a, T> DerefMut for Guard<'a, T> {
            fn deref_mut(&mut self) -> &mut T {
                &mut self.inner
            }
        }
    }
}

pub mod actors {
    pub mod job {
        use super::super::base::ticket::Ticket;

        #[derive(Clone, Copy, PartialEq, Eq, Debug)]
        pub enum Stage {
            Queued,
            Starting,
            Running,
            Yielded,
            Finished,
            Failed,
            Stopped,
        }

        impl Stage {
            pub fn is_terminal(&self) -> bool {
                matches!(self, Stage::Finished | Stage::Failed | Stage::Stopped)
            }
            pub fn word(&self) -> u64 {
                match self {
                    Stage::Queued => 0,
                    Stage::Starting => 1,
                    Stage::Running => 2,
                    Stage::Yielded => 3,
                    Stage::Finished => 4,
                    Stage::Failed => 5,
                    Stage::Stopped => 6,
                }
            }
        }

        #[derive(Clone, Debug)]
        pub struct Holder {
            pub ticket: Ticket,
            pub actor: u64,
            pub heap: u64,
            pub thread: u64,
            pub source: Vec<u8>,
            pub chunkname: String,
            pub stage: Stage,
            pub report: String,
        }

        impl Holder {
            pub fn new(ticket: Ticket, actor: u64, source: Vec<u8>) -> Holder {
                Holder {
                    ticket,
                    actor,
                    heap: 0,
                    thread: 0,
                    source,
                    chunkname: "=Eclipse".to_string(),
                    stage: Stage::Queued,
                    report: String::new(),
                }
            }
        }
    }

    pub mod scripts {
        use std::collections::HashMap;

        #[derive(Clone, Debug, Default)]
        pub struct Script {
            pub actor: u64,
            pub heap: u64,
            pub env_pending: bool,
            pub env_captured: bool,
            pub listed: bool,
            pub consumer: u64,
        }

        #[derive(Default)]
        pub struct Scripts {
            by_actor: HashMap<u64, Script>,
        }

        impl Scripts {
            pub fn insert(&mut self, actor: u64, heap: u64) -> bool {
                let fresh = !self.by_actor.contains_key(&actor);
                let entry = self.by_actor.entry(actor).or_default();
                entry.actor = actor;
                if heap != 0 {
                    entry.heap = heap;
                }
                fresh
            }
            pub fn remove(&mut self, actor: u64) -> Option<Script> {
                self.by_actor.remove(&actor)
            }
            pub fn set_env_pending(&mut self, actor: u64, pending: bool) -> bool {
                match self.by_actor.get_mut(&actor) {
                    Some(script) => {
                        script.env_pending = pending;
                        if !pending {
                            script.env_captured = true;
                        }
                        true
                    }
                    None => false,
                }
            }
            pub fn get(&self, actor: u64) -> Option<&Script> {
                self.by_actor.get(&actor)
            }
            pub fn get_mut(&mut self, actor: u64) -> Option<&mut Script> {
                self.by_actor.get_mut(&actor)
            }
            pub fn len(&self) -> usize {
                self.by_actor.len()
            }
            pub fn actors(&self) -> Vec<u64> {
                let mut out: Vec<u64> = self.by_actor.keys().copied().collect();
                out.sort_unstable();
                out
            }
        }
    }

    pub mod table {
        use super::job::{Holder, Stage};
        use super::super::base::ticket::Ticket;
        use std::collections::VecDeque;

        #[derive(Default)]
        pub struct JobTable {
            queued: VecDeque<Holder>,
            running: Vec<Holder>,
            history: Vec<Holder>,
        }

        impl JobTable {
            pub fn submit_using(&mut self, holder: Holder) -> Ticket {
                let ticket = holder.ticket;
                self.queued.push_back(holder);
                ticket
            }
            pub fn take_next(&mut self) -> Option<Holder> {
                let mut holder = self.queued.pop_front()?;
                holder.stage = Stage::Starting;
                self.running.push(holder.clone());
                Some(holder)
            }
            pub fn finish(&mut self, ticket: Ticket, stage: Stage, report: String) -> bool {
                if let Some(pos) = self.running.iter().position(|h| h.ticket == ticket) {
                    let mut holder = self.running.remove(pos);
                    holder.stage = stage;
                    holder.report = report;
                    self.record(holder);
                    return true;
                }
                if let Some(pos) = self.queued.iter().position(|h| h.ticket == ticket) {
                    let mut holder = self.queued.remove(pos).unwrap();
                    holder.stage = stage;
                    holder.report = report;
                    self.record(holder);
                    return true;
                }
                false
            }
            pub fn record(&mut self, holder: Holder) {
                self.history.push(holder);
                if self.history.len() > 256 {
                    self.history.remove(0);
                }
            }
            pub fn stop_queued(&mut self, actor: u64) -> usize {
                let mut stopped = Vec::new();
                self.queued.retain(|h| {
                    if actor == 0 || h.actor == actor {
                        stopped.push(h.clone());
                        false
                    } else {
                        true
                    }
                });
                let count = stopped.len();
                for mut holder in stopped {
                    holder.stage = Stage::Stopped;
                    self.record(holder);
                }
                count
            }
            pub fn stop_running(&mut self, actor: u64) -> usize {
                let mut count = 0;
                for holder in self.running.iter_mut() {
                    if (actor == 0 || holder.actor == actor) && !holder.stage.is_terminal() {
                        holder.stage = Stage::Stopped;
                        count += 1;
                    }
                }
                count
            }
            pub fn queued_len(&self) -> usize {
                self.queued.len()
            }
            pub fn running_len(&self) -> usize {
                self.running.len()
            }
            pub fn job_of(&self, actor: u64) -> Option<Ticket> {
                self.running
                    .iter()
                    .chain(self.queued.iter())
                    .find(|h| h.actor == actor)
                    .map(|h| h.ticket)
            }
            pub fn stage_of(&self, ticket: Ticket) -> Option<Stage> {
                self.running
                    .iter()
                    .chain(self.queued.iter())
                    .chain(self.history.iter())
                    .find(|h| h.ticket == ticket)
                    .map(|h| h.stage)
            }
            pub fn set_stage(&mut self, ticket: Ticket, stage: Stage) -> bool {
                for holder in self.running.iter_mut().chain(self.queued.iter_mut()) {
                    if holder.ticket == ticket {
                        holder.stage = stage;
                        return true;
                    }
                }
                false
            }
            pub fn work_pending(&self) -> bool {
                !self.queued.is_empty()
            }
        }
    }

    pub mod glance {
        use super::scripts::Scripts;
        use super::table::JobTable;

        #[derive(Clone, Debug, Default)]
        pub struct Row {
            pub actor: u64,
            pub heap: u64,
            pub queued: usize,
            pub running: usize,
            pub env_captured: bool,
        }

        #[derive(Default)]
        pub struct Table {
            rows: Vec<Row>,
            generation: u64,
        }

        impl Table {
            pub fn publish(&mut self, rows: Vec<Row>) {
                self.rows = rows;
                self.generation += 1;
            }
            pub fn rows(&self) -> &[Row] {
                &self.rows
            }
            pub fn generation(&self) -> u64 {
                self.generation
            }
        }

        pub struct GlanceWriter;

        impl GlanceWriter {
            pub fn rebuild(scripts: &Scripts, jobs: &JobTable) -> Vec<Row> {
                scripts
                    .actors()
                    .into_iter()
                    .map(|actor| {
                        let script = scripts.get(actor);
                        Row {
                            actor,
                            heap: script.map(|s| s.heap).unwrap_or(0),
                            queued: jobs.queued_len(),
                            running: jobs.running_len(),
                            env_captured: script.map(|s| s.env_captured).unwrap_or(false),
                        }
                    })
                    .collect()
            }
        }
    }

    pub mod system {
        use super::glance::{GlanceWriter, Table};
        use super::job::{Holder, Stage};
        use super::scripts::Scripts;
        use super::table::JobTable;
        use super::super::base::ticket::Ticket;
        use std::collections::{HashMap, HashSet};

        #[derive(Default)]
        pub struct Channel {
            pub next_id: u64,
            pub open: HashSet<u64>,
            pub notices: Vec<(u64, Vec<u8>)>,
            pub replies: Vec<(u64, Vec<u8>)>,
            pub releases: Vec<u64>,
        }

        #[derive(Default)]
        pub struct ActorJobs {
            pub scripts: Scripts,
            pub jobs: JobTable,
            pub glance: Table,
            pub channels: HashMap<u64, Channel>,
            pub bound_threads: HashMap<u64, u64>,
            pub entered: HashSet<u64>,
            pub acknowledged: HashSet<u64>,
            pub input_done: HashSet<u64>,
            pub tick_attached: HashSet<u64>,
            pub tick_failed: HashSet<u64>,
            pub claims: HashMap<u64, u64>,
        }

        impl ActorJobs {
            pub fn observe(&mut self, actor: u64, heap: u64) -> bool {
                let fresh = self.scripts.insert(actor, heap);
                self.publish();
                fresh
            }
            pub fn close(&mut self, actor: u64) -> bool {
                let existed = self.scripts.remove(actor).is_some();
                self.jobs.stop_queued(actor);
                self.jobs.stop_running(actor);
                self.channels.remove(&actor);
                self.bound_threads.remove(&actor);
                self.entered.remove(&actor);
                self.claims.remove(&actor);
                self.publish();
                existed
            }
            pub fn publish(&mut self) {
                let rows = GlanceWriter::rebuild(&self.scripts, &self.jobs);
                self.glance.publish(rows);
            }
            pub fn revisit(&mut self, actor: u64) -> bool {
                if self.scripts.get(actor).is_none() {
                    return false;
                }
                self.publish();
                true
            }
            pub fn submit(&mut self, ticket: Ticket, actor: u64, source: Vec<u8>) -> Ticket {
                self.scripts.insert(actor, 0);
                self.jobs.submit_using(Holder::new(ticket, actor, source))
            }
            pub fn finish(&mut self, ticket: Ticket, ok: bool, report: String) -> bool {
                let stage = if ok { Stage::Finished } else { Stage::Failed };
                self.jobs.finish(ticket, stage, report)
            }
            pub fn channel_register(&mut self, actor: u64) -> u64 {
                let channel = self.channels.entry(actor).or_default();
                channel.next_id += 1;
                let id = channel.next_id;
                channel.open.insert(id);
                id
            }
            pub fn channel_free_id(&mut self, actor: u64) -> u64 {
                let channel = self.channels.entry(actor).or_default();
                let mut id = 1;
                while channel.open.contains(&id) {
                    id += 1;
                }
                id
            }
            pub fn channel_event(&mut self, actor: u64, id: u64, payload: Vec<u8>) -> bool {
                match self.channels.get_mut(&actor) {
                    Some(channel) if channel.open.contains(&id) => {
                        channel.notices.push((id, payload));
                        true
                    }
                    _ => false,
                }
            }
        }
    }
}

pub mod memory {
    use std::collections::HashMap;
    use std::sync::Arc;

    #[derive(Clone, Debug, Default, PartialEq, Eq)]
    pub struct MemoryRange {
        pub start: u64,
        pub end: u64,
        pub perms: u8,
        pub path: String,
    }

    impl MemoryRange {
        pub fn len(&self) -> u64 {
            self.end.saturating_sub(self.start)
        }
        pub fn contains(&self, addr: u64) -> bool {
            addr >= self.start && addr < self.end
        }
    }

    #[derive(Debug, Default)]
    pub struct MemorySnapshot {
        ranges: Vec<MemoryRange>,
    }

    impl MemorySnapshot {
        pub fn from_ranges(mut ranges: Vec<MemoryRange>) -> Arc<MemorySnapshot> {
            ranges.retain(|r| r.end > r.start);
            ranges.sort_unstable_by(|a, b| a.start.cmp(&b.start).then(a.end.cmp(&b.end)));
            let mut merged: Vec<MemoryRange> = Vec::with_capacity(ranges.len());
            for range in ranges {
                match merged.last_mut() {
                    Some(last) if range.start <= last.end && range.path == last.path => {
                        if range.end > last.end {
                            last.end = range.end;
                        }
                    }
                    _ => merged.push(range),
                }
            }
            Arc::new(MemorySnapshot { ranges: merged })
        }
        pub fn ranges(&self) -> &[MemoryRange] {
            &self.ranges
        }
        pub fn find(&self, addr: u64) -> Option<&MemoryRange> {
            let idx = self.ranges.partition_point(|r| r.start <= addr);
            if idx == 0 {
                return None;
            }
            let range = &self.ranges[idx - 1];
            if range.contains(addr) {
                Some(range)
            } else {
                None
            }
        }
        pub fn total_bytes(&self) -> u64 {
            self.ranges.iter().map(|r| r.len()).sum()
        }
    }

    #[derive(Default)]
    pub struct MapsParser {
        pending: String,
        ranges: Vec<MemoryRange>,
    }

    impl MapsParser {
        pub fn new() -> MapsParser {
            MapsParser::default()
        }
        pub fn parse_line(line: &str) -> Option<MemoryRange> {
            let mut parts = line.split_whitespace();
            let span = parts.next()?;
            let (start_s, end_s) = span.split_once('-')?;
            let start = u64::from_str_radix(start_s, 16).ok()?;
            let end = u64::from_str_radix(end_s, 16).ok()?;
            let perms_s = parts.next().unwrap_or("");
            let mut perms = 0u8;
            for c in perms_s.chars() {
                perms |= match c {
                    'r' => 1,
                    'w' => 2,
                    'x' => 4,
                    's' => 8,
                    _ => 0,
                };
            }
            let path = parts.nth(3).unwrap_or("").to_string();
            Some(MemoryRange { start, end, perms, path })
        }
        pub fn feed(&mut self, chunk: &str) {
            self.pending.push_str(chunk);
            while let Some(pos) = self.pending.find('\n') {
                let line: String = self.pending.drain(..=pos).collect();
                if let Some(range) = MapsParser::parse_line(line.trim_end()) {
                    self.ranges.push(range);
                }
            }
        }
        pub fn finish(mut self) -> Arc<MemorySnapshot> {
            if !self.pending.trim().is_empty() {
                if let Some(range) = MapsParser::parse_line(self.pending.trim()) {
                    self.ranges.push(range);
                }
            }
            MemorySnapshot::from_ranges(self.ranges)
        }
    }

    #[derive(Default)]
    pub struct CacheState {
        entries: HashMap<u64, Vec<u8>>,
        snapshot: Option<Arc<MemorySnapshot>>,
        generation: u64,
        refreshing: bool,
    }

    impl CacheState {
        pub fn get(&self, key: u64) -> Option<&[u8]> {
            self.entries.get(&key).map(|v| v.as_slice())
        }
        pub fn store(&mut self, key: u64, value: Vec<u8>) {
            self.entries.insert(key, value);
            self.generation += 1;
        }
        pub fn invalidate(&mut self, key: u64) -> bool {
            if key == 0 {
                let had = !self.entries.is_empty() || self.snapshot.is_some();
                self.entries.clear();
                self.snapshot = None;
                self.generation += 1;
                return had;
            }
            self.entries.remove(&key).is_some()
        }
        pub fn try_refresh_gate(&mut self) -> bool {
            if self.refreshing {
                return false;
            }
            self.refreshing = true;
            true
        }
        pub fn refresh_done(&mut self, snapshot: Arc<MemorySnapshot>) {
            self.snapshot = Some(snapshot);
            self.refreshing = false;
            self.generation += 1;
        }
        pub fn snapshot(&self) -> Option<Arc<MemorySnapshot>> {
            self.snapshot.clone()
        }
        pub fn generation(&self) -> u64 {
            self.generation
        }
    }
}

pub mod engine {
    pub mod chunk_context {
        use std::collections::{HashMap, HashSet};

        #[derive(Default)]
        pub struct AddrTable {
            addrs: HashMap<u64, u64>,
            reserved: usize,
        }

        impl AddrTable {
            pub fn reserve_for(&mut self, count: usize) {
                if count > self.reserved {
                    self.addrs.reserve(count - self.reserved);
                    self.reserved = count;
                }
            }
            pub fn insert(&mut self, proto: u64, addr: u64) {
                self.addrs.insert(proto, addr);
            }
            pub fn get(&self, proto: u64) -> Option<u64> {
                self.addrs.get(&proto).copied()
            }
            pub fn len(&self) -> usize {
                self.addrs.len()
            }
            pub fn clear(&mut self) {
                self.addrs.clear();
            }
        }

        #[derive(Default)]
        pub struct ProtoSet {
            live: HashSet<u64>,
            retired: HashSet<u64>,
        }

        impl ProtoSet {
            pub fn new() -> ProtoSet {
                ProtoSet::default()
            }
            pub fn insert_batch(&mut self, protos: &[u64]) -> usize {
                let mut added = 0;
                for proto in protos {
                    if self.live.insert(*proto) {
                        added += 1;
                    }
                    self.retired.remove(proto);
                }
                added
            }
            pub fn contains(&self, proto: u64) -> bool {
                self.live.contains(&proto)
            }
            pub fn retire(&mut self, proto: u64) -> bool {
                if self.live.remove(&proto) {
                    self.retired.insert(proto);
                    true
                } else {
                    false
                }
            }
            pub fn is_retired(&self, proto: u64) -> bool {
                self.retired.contains(&proto)
            }
            pub fn len(&self) -> usize {
                self.live.len()
            }
        }
    }

    pub mod table {
        use super::super::actors::job::{Holder, Stage};
        use super::super::base::ticket::Ticket;
        use std::collections::VecDeque;

        #[derive(Clone, Copy, Debug, Default)]
        pub struct Stats {
            pub submitted: u64,
            pub finished: u64,
            pub failed: u64,
            pub faults: u64,
            pub queued: usize,
            pub running: usize,
        }

        #[derive(Default)]
        pub struct EngineJobs {
            queued: VecDeque<Holder>,
            running: Option<Holder>,
            history: Vec<Holder>,
            stats: Stats,
            next_rooted: VecDeque<u64>,
        }

        impl EngineJobs {
            pub fn submit(&mut self, holder: Holder) -> Ticket {
                let ticket = holder.ticket;
                self.queued.push_back(holder);
                self.stats.submitted += 1;
                ticket
            }
            pub fn take_next(&mut self) -> Option<Holder> {
                if self.running.is_some() {
                    return None;
                }
                let mut holder = self.queued.pop_front()?;
                holder.stage = Stage::Running;
                self.running = Some(holder.clone());
                Some(holder)
            }
            pub fn finish(&mut self, ticket: Ticket, ok: bool, report: String) -> bool {
                match self.running.take() {
                    Some(mut holder) if holder.ticket == ticket => {
                        holder.stage = if ok { Stage::Finished } else { Stage::Failed };
                        holder.report = report;
                        if ok {
                            self.stats.finished += 1;
                        } else {
                            self.stats.failed += 1;
                        }
                        self.record(holder);
                        true
                    }
                    other => {
                        self.running = other;
                        false
                    }
                }
            }
            pub fn record(&mut self, holder: Holder) {
                self.history.push(holder);
                if self.history.len() > 256 {
                    self.history.remove(0);
                }
            }
            pub fn stats(&self) -> Stats {
                let mut stats = self.stats;
                stats.queued = self.queued.len();
                stats.running = if self.running.is_some() { 1 } else { 0 };
                stats
            }
            pub fn stop_queued_with(&mut self, actor: u64) -> usize {
                let before = self.queued.len();
                self.queued.retain(|h| actor != 0 && h.actor != actor);
                before - self.queued.len()
            }
            pub fn cancel(&mut self, ticket: Ticket) -> bool {
                if let Some(pos) = self.queued.iter().position(|h| h.ticket == ticket) {
                    self.queued.remove(pos);
                    return true;
                }
                match &mut self.running {
                    Some(holder) if holder.ticket == ticket => {
                        holder.stage = Stage::Stopped;
                        true
                    }
                    _ => false,
                }
            }
            pub fn fault(&mut self, ticket: Ticket) -> bool {
                self.stats.faults += 1;
                self.finish(ticket, false, "fault".to_string())
            }
            pub fn running_ticket(&self) -> Option<Ticket> {
                self.running.as_ref().map(|h| h.ticket)
            }
            pub fn queued_len(&self) -> usize {
                self.queued.len()
            }
            pub fn queue_rooted(&mut self, id: u64) {
                self.next_rooted.push_back(id);
            }
            pub fn next_rooted(&mut self) -> Option<u64> {
                self.next_rooted.pop_front()
            }
        }
    }
}

pub mod runtime {
    use std::collections::HashSet;

    #[derive(Clone, Copy, PartialEq, Eq, Debug)]
    pub enum Admission {
        Idle,
        Installed,
        Paused,
        Failed,
    }

    impl Admission {
        pub fn word(&self) -> i32 {
            match self {
                Admission::Idle => 0,
                Admission::Installed => 1,
                Admission::Paused => 2,
                Admission::Failed => 3,
            }
        }
        pub fn from_word(word: i32) -> Admission {
            match word {
                1 => Admission::Installed,
                2 => Admission::Paused,
                3 => Admission::Failed,
                _ => Admission::Idle,
            }
        }
    }

    #[derive(Clone, Copy, PartialEq, Eq, Debug)]
    pub enum SessionPhase {
        Uninstalled,
        Installing,
        RootsReady,
        Prepared,
        RolledBack,
        SetupFailed,
    }

    impl SessionPhase {
        pub fn word(&self) -> u64 {
            match self {
                SessionPhase::Uninstalled => 0,
                SessionPhase::Installing => 1,
                SessionPhase::RootsReady => 2,
                SessionPhase::Prepared => 3,
                SessionPhase::RolledBack => 4,
                SessionPhase::SetupFailed => 5,
            }
        }
    }

    pub mod heaps {
        use std::collections::HashMap;

        #[derive(Clone, Copy, Debug, Default)]
        pub struct HeapInfo {
            pub epoch: u64,
            pub observations: u64,
            pub alive: bool,
        }

        pub struct Heaps<const N: usize> {
            slots: [Option<(u64, HeapInfo)>; N],
            overflow: HashMap<u64, HeapInfo>,
            epoch: u64,
        }

        impl<const N: usize> Default for Heaps<N> {
            fn default() -> Heaps<N> {
                Heaps { slots: [None; N], overflow: HashMap::new(), epoch: 0 }
            }
        }

        impl<const N: usize> Heaps<N> {
            pub fn observe(&mut self, heap: u64) -> u64 {
                self.epoch += 1;
                let epoch = self.epoch;
                if let Some(info) = self.get_mut(heap) {
                    info.epoch = epoch;
                    info.observations += 1;
                    info.alive = true;
                    return epoch;
                }
                let info = HeapInfo { epoch, observations: 1, alive: true };
                for slot in self.slots.iter_mut() {
                    if slot.is_none() {
                        *slot = Some((heap, info));
                        return epoch;
                    }
                }
                self.overflow.insert(heap, info);
                epoch
            }
            fn get_mut(&mut self, heap: u64) -> Option<&mut HeapInfo> {
                for slot in self.slots.iter_mut() {
                    if let Some((id, info)) = slot {
                        if *id == heap {
                            return Some(info);
                        }
                    }
                }
                self.overflow.get_mut(&heap)
            }
            pub fn destroy(&mut self, heap: u64) -> bool {
                for slot in self.slots.iter_mut() {
                    if matches!(slot, Some((id, _)) if *id == heap) {
                        *slot = None;
                        return true;
                    }
                }
                self.overflow.remove(&heap).is_some()
            }
            pub fn alive_count(&self) -> usize {
                self.slots.iter().filter(|s| s.is_some()).count() + self.overflow.len()
            }
            pub fn epoch(&self) -> u64 {
                self.epoch
            }
        }
    }

    pub mod sockets {
        use super::super::base::ticket::Ticket;
        use std::collections::{HashMap, HashSet};

        #[derive(Clone, Copy, Debug, Default)]
        pub struct Counters {
            pub opened: u64,
            pub closed: u64,
            pub served: u64,
            pub collected: u64,
        }

        impl Counters {
            pub fn fold(&mut self, other: &Counters) {
                self.opened += other.opened;
                self.closed += other.closed;
                self.served += other.served;
                self.collected += other.collected;
            }
        }

        #[derive(Clone, Debug)]
        pub struct Serve {
            pub ticket: Ticket,
            pub socket: u64,
            pub heap: u64,
        }

        #[derive(Clone, Debug)]
        pub struct Socket {
            pub id: u64,
            pub heap: u64,
            pub listening: bool,
            pub claimed_by: u64,
            pub waiters: Vec<u64>,
            pub boundary: u64,
        }

        #[derive(Default)]
        pub struct Sockets {
            by_id: HashMap<u64, Socket>,
            pub counters: Counters,
            serve_queue: Vec<Serve>,
        }

        impl Sockets {
            pub fn open(&mut self, id: u64, heap: u64) -> bool {
                if self.by_id.contains_key(&id) {
                    return false;
                }
                self.by_id.insert(
                    id,
                    Socket { id, heap, listening: false, claimed_by: 0, waiters: Vec::new(), boundary: 0 },
                );
                self.counters.opened += 1;
                true
            }
            pub fn close(&mut self, id: u64) -> bool {
                if self.by_id.remove(&id).is_some() {
                    self.counters.closed += 1;
                    self.serve_queue.retain(|s| s.socket != id);
                    true
                } else {
                    false
                }
            }
            pub fn close_all(&mut self) -> usize {
                let count = self.by_id.len();
                self.counters.closed += count as u64;
                self.by_id.clear();
                self.serve_queue.clear();
                count
            }
            pub fn close_heap(&mut self, heap: u64) -> usize {
                let ids: Vec<u64> =
                    self.by_id.values().filter(|s| s.heap == heap).map(|s| s.id).collect();
                let count = ids.len();
                for id in ids {
                    self.close(id);
                }
                count
            }
            pub fn get_mut(&mut self, id: u64) -> Option<&mut Socket> {
                self.by_id.get_mut(&id)
            }
            pub fn get(&self, id: u64) -> Option<&Socket> {
                self.by_id.get(&id)
            }
            pub fn claim(&mut self, id: u64, ticket: Ticket, heap: u64) -> bool {
                match self.by_id.get_mut(&id) {
                    Some(socket) => {
                        socket.claimed_by = ticket.0;
                        self.serve_queue.push(Serve { ticket, socket: id, heap });
                        self.serve_queue.sort_unstable_by_key(|s| s.ticket);
                        true
                    }
                    None => false,
                }
            }
            pub fn next_listener(&self) -> Option<u64> {
                let mut ids: Vec<u64> =
                    self.by_id.values().filter(|s| s.listening).map(|s| s.id).collect();
                ids.sort_unstable();
                ids.into_iter().next()
            }
            pub fn count(&self) -> usize {
                self.by_id.len()
            }
            pub fn live_ids(&self) -> Vec<u64> {
                let mut ids: Vec<u64> = self.by_id.keys().copied().collect();
                ids.sort_unstable();
                ids
            }
            pub fn forget_waiter(&mut self, waiter: u64) -> usize {
                let mut removed = 0;
                for socket in self.by_id.values_mut() {
                    let before = socket.waiters.len();
                    socket.waiters.retain(|w| *w != waiter);
                    removed += before - socket.waiters.len();
                }
                removed
            }
            pub fn waiter_heaps(&self) -> HashSet<u64> {
                self.by_id.values().map(|s| s.heap).collect()
            }
        }
    }

    pub mod teleport {
        use std::collections::VecDeque;

        #[derive(Clone, Debug)]
        pub struct Teleport {
            pub id: u64,
            pub place_id: u64,
            pub submitted: bool,
            pub result: i32,
        }

        #[derive(Default)]
        pub struct TeleportQueue {
            queue: VecDeque<Teleport>,
            live: Vec<Teleport>,
            last_result: i32,
        }

        impl TeleportQueue {
            pub fn queue(&mut self, id: u64, place_id: u64) {
                self.queue.push_back(Teleport { id, place_id, submitted: false, result: 0 });
            }
            pub fn submitting(&mut self, id: u64) -> bool {
                for teleport in self.queue.iter_mut() {
                    if teleport.id == id {
                        teleport.submitted = true;
                        return true;
                    }
                }
                false
            }
            pub fn next(&mut self) -> Option<Teleport> {
                let teleport = self.queue.pop_front()?;
                self.live.push(teleport.clone());
                Some(teleport)
            }
            pub fn remove(&mut self, id: u64) -> bool {
                let before = self.queue.len() + self.live.len();
                self.queue.retain(|t| t.id != id);
                self.live.retain(|t| t.id != id);
                self.queue.len() + self.live.len() != before
            }
            pub fn result(&mut self, id: u64, code: i32) -> bool {
                self.last_result = code;
                for teleport in self.live.iter_mut().chain(self.queue.iter_mut()) {
                    if teleport.id == id {
                        teleport.result = code;
                        return true;
                    }
                }
                false
            }
            pub fn clear(&mut self) {
                self.queue.clear();
                self.live.clear();
            }
            pub fn queued_len(&self) -> usize {
                self.queue.len()
            }
            pub fn live_len(&self) -> usize {
                self.live.len()
            }
            pub fn last_result(&self) -> i32 {
                self.last_result
            }
        }
    }

    pub mod async_slots {
        use std::collections::{HashMap, HashSet};

        #[derive(Clone, Debug)]
        pub struct Slot {
            pub id: u64,
            pub actor: u64,
            pub thread: u64,
            pub ready: bool,
            pub paced: bool,
            pub cancelled: bool,
        }

        #[derive(Default)]
        pub struct AsyncSlots {
            slots: HashMap<u64, Slot>,
            orphans: Vec<u64>,
        }

        impl AsyncSlots {
            pub fn begin(&mut self, id: u64, actor: u64, thread: u64, paced: bool) {
                self.slots.insert(
                    id,
                    Slot { id, actor, thread, ready: false, paced, cancelled: false },
                );
            }
            pub fn mark_ready(&mut self, id: u64) -> bool {
                match self.slots.get_mut(&id) {
                    Some(slot) => {
                        slot.ready = true;
                        true
                    }
                    None => false,
                }
            }
            pub fn take_ready(&mut self) -> Option<Slot> {
                let id = self
                    .slots
                    .values()
                    .filter(|s| s.ready && !s.cancelled)
                    .map(|s| s.id)
                    .min()?;
                self.slots.remove(&id)
            }
            pub fn take_unpaced(&mut self) -> Option<Slot> {
                let id = self
                    .slots
                    .values()
                    .filter(|s| s.ready && !s.paced && !s.cancelled)
                    .map(|s| s.id)
                    .min()?;
                self.slots.remove(&id)
            }
            pub fn take_actor(&mut self, actor: u64) -> Option<Slot> {
                let id = self
                    .slots
                    .values()
                    .filter(|s| s.actor == actor && s.ready)
                    .map(|s| s.id)
                    .min()?;
                self.slots.remove(&id)
            }
            pub fn take_orphan(&mut self) -> Option<u64> {
                if self.orphans.is_empty() {
                    None
                } else {
                    Some(self.orphans.remove(0))
                }
            }
            pub fn remove(&mut self, id: u64) -> bool {
                self.slots.remove(&id).is_some()
            }
            pub fn cancel_thread(&mut self, thread: u64) -> usize {
                let mut count = 0;
                for slot in self.slots.values_mut() {
                    if slot.thread == thread && !slot.cancelled {
                        slot.cancelled = true;
                        slot.ready = true;
                        count += 1;
                    }
                }
                count
            }
            pub fn cancel_next(&mut self) -> Option<u64> {
                let id = self.slots.keys().copied().min()?;
                if let Some(slot) = self.slots.get_mut(&id) {
                    slot.cancelled = true;
                    slot.ready = true;
                }
                Some(id)
            }
            pub fn orphan_actor(&mut self, actor: u64) {
                let ids: Vec<u64> =
                    self.slots.values().filter(|s| s.actor == actor).map(|s| s.id).collect();
                for id in ids {
                    self.slots.remove(&id);
                    self.orphans.push(id);
                }
            }
            pub fn waiting(&self) -> usize {
                self.slots.values().filter(|s| !s.ready).count()
            }
            pub fn threads(&self) -> HashSet<u64> {
                self.slots.values().map(|s| s.thread).collect()
            }
        }
    }

    pub mod autoexec {
        use std::collections::VecDeque;

        #[derive(Default)]
        pub struct Autoexec {
            queue: VecDeque<Vec<u8>>,
            last_result: i32,
            place_loaded: bool,
        }

        impl Autoexec {
            pub fn queue(&mut self, source: Vec<u8>) {
                self.queue.push_back(source);
            }
            pub fn place_loaded(&mut self) -> usize {
                self.place_loaded = true;
                self.queue.len()
            }
            pub fn next(&mut self) -> Option<Vec<u8>> {
                if !self.place_loaded {
                    return None;
                }
                self.queue.pop_front()
            }
            pub fn result(&mut self, code: i32) -> i32 {
                self.last_result = code;
                code
            }
            pub fn pending(&self) -> usize {
                self.queue.len()
            }
            pub fn last_result(&self) -> i32 {
                self.last_result
            }
        }
    }

    pub mod timeline {
        use std::collections::HashMap;

        #[derive(Clone, Copy, Debug, Default)]
        pub struct Entry {
            pub actor: u64,
            pub started: u64,
            pub duration: u64,
            pub events: u64,
        }

        #[derive(Default)]
        pub struct Timeline {
            entries: HashMap<u64, Entry>,
            clock: u64,
        }

        impl Timeline {
            pub fn tick(&mut self, actor: u64, now: u64) {
                self.clock = now;
                let entry = self.entries.entry(actor).or_insert(Entry {
                    actor,
                    started: now,
                    duration: 0,
                    events: 0,
                });
                entry.duration = now.saturating_sub(entry.started);
                entry.events += 1;
            }
            pub fn actor(&self, actor: u64) -> Option<Entry> {
                self.entries.get(&actor).copied()
            }
            pub fn duration(&self, actor: u64) -> u64 {
                self.entries.get(&actor).map(|e| e.duration).unwrap_or(0)
            }
            pub fn snapshot(&self) -> Vec<Entry> {
                let mut out: Vec<Entry> = self.entries.values().copied().collect();
                out.sort_unstable_by_key(|e| e.actor);
                out
            }
            pub fn clock(&self) -> u64 {
                self.clock
            }
        }
    }

    #[derive(Clone, Copy, Debug, Default)]
    pub struct Facts {
        pub admission: i32,
        pub phase: u64,
        pub place_id: u64,
        pub heaps: usize,
        pub actors: usize,
        pub sockets: usize,
        pub async_waiting: usize,
    }

    pub struct Runtime {
        pub admission: Admission,
        pub phase: SessionPhase,
        pub place_id: u64,
        pub game_id: u64,
        pub selected_global: u64,
        pub session_owner: u64,
        pub drive_foreign: bool,
        pub actor_running: bool,
        pub heaps: heaps::Heaps<64>,
        pub sockets: sockets::Sockets,
        pub teleport: teleport::TeleportQueue,
        pub async_slots: async_slots::AsyncSlots,
        pub autoexec: autoexec::Autoexec,
        pub timeline: timeline::Timeline,
        pub place_observations: Vec<(u64, u64)>,
        pub foreign_threads: HashSet<u64>,
    }

    impl Default for Runtime {
        fn default() -> Runtime {
            Runtime {
                admission: Admission::Idle,
                phase: SessionPhase::Uninstalled,
                place_id: 0,
                game_id: 0,
                selected_global: 0,
                session_owner: 0,
                drive_foreign: false,
                actor_running: false,
                heaps: heaps::Heaps::default(),
                sockets: sockets::Sockets::default(),
                teleport: teleport::TeleportQueue::default(),
                async_slots: async_slots::AsyncSlots::default(),
                autoexec: autoexec::Autoexec::default(),
                timeline: timeline::Timeline::default(),
                place_observations: Vec::new(),
                foreign_threads: HashSet::new(),
            }
        }
    }

    impl Runtime {
        pub fn check_place(&self, place_id: u64) -> bool {
            self.place_id != 0 && self.place_id == place_id
        }
        pub fn place_loaded(&mut self, place_id: u64, game_id: u64) {
            self.place_id = place_id;
            self.game_id = game_id;
            self.place_observations.push((place_id, game_id));
            self.autoexec.place_loaded();
        }
        pub fn leave_begin(&mut self) {
            self.place_id = 0;
            self.game_id = 0;
            self.teleport.clear();
        }
        pub fn destroy_heap(&mut self, heap: u64) -> bool {
            self.sockets.close_heap(heap);
            self.heaps.destroy(heap)
        }
        pub fn drive_foreign(&mut self, thread: u64) -> bool {
            self.foreign_threads.insert(thread);
            self.drive_foreign
        }
        pub fn facts(&self, actors: usize) -> Facts {
            Facts {
                admission: self.admission.word(),
                phase: self.phase.word(),
                place_id: self.place_id,
                heaps: self.heaps.alive_count(),
                actors,
                sockets: self.sockets.count(),
                async_waiting: self.async_slots.waiting(),
            }
        }
        pub fn verdict(&self) -> i32 {
            match self.admission {
                Admission::Idle => 0,
                Admission::Installed => {
                    if self.phase == SessionPhase::Prepared {
                        2
                    } else {
                        1
                    }
                }
                Admission::Paused => 3,
                Admission::Failed => -1,
            }
        }
    }
}

pub mod security {
    use std::collections::{HashMap, HashSet};

    #[derive(Clone, Copy, PartialEq, Eq, Debug)]
    pub enum LookupKind {
        Unknown,
        Allowed,
        BlockedMember,
        BlacklistedClass,
        BlockedClosure,
        Tainted,
    }

    impl LookupKind {
        pub fn word(&self) -> i32 {
            match self {
                LookupKind::Unknown => 0,
                LookupKind::Allowed => 1,
                LookupKind::BlockedMember => 2,
                LookupKind::BlacklistedClass => 3,
                LookupKind::BlockedClosure => 4,
                LookupKind::Tainted => 5,
            }
        }
    }

    #[derive(Default)]
    pub struct Security {
        tainted_closures: HashSet<u64>,
        tainted_protos: HashSet<u64>,
        tainted_threads: HashSet<u64>,
        blocked_members: HashMap<String, HashSet<String>>,
        blacklisted_classes: HashSet<String>,
        blocked_cclosures: HashSet<String>,
    }

    impl Security {
        pub fn taint_closure(&mut self, id: u64) {
            self.tainted_closures.insert(id);
        }
        pub fn taint_proto(&mut self, id: u64) {
            self.tainted_protos.insert(id);
        }
        pub fn taint_thread(&mut self, id: u64) {
            self.tainted_threads.insert(id);
        }
        pub fn is_closure_tainted(&self, id: u64) -> bool {
            self.tainted_closures.contains(&id)
        }
        pub fn is_proto_tainted(&self, id: u64) -> bool {
            self.tainted_protos.contains(&id)
        }
        pub fn is_thread_tainted(&self, id: u64) -> bool {
            self.tainted_threads.contains(&id)
        }
        pub fn has_taints(&self) -> bool {
            !self.tainted_closures.is_empty()
                || !self.tainted_protos.is_empty()
                || !self.tainted_threads.is_empty()
        }
        pub fn clear_taints(&mut self) {
            self.tainted_closures.clear();
            self.tainted_protos.clear();
            self.tainted_threads.clear();
        }
        pub fn block_member(&mut self, class: &str, member: &str) {
            self.blocked_members
                .entry(class.to_string())
                .or_default()
                .insert(member.to_string());
        }
        pub fn blacklist_class(&mut self, class: &str) {
            self.blacklisted_classes.insert(class.to_string());
        }
        pub fn block_cclosure(&mut self, name: &str) {
            self.blocked_cclosures.insert(name.to_string());
        }
        pub fn member_blocked(&self, class: &str, member: &str) -> bool {
            if self.blacklisted_classes.contains(class) {
                return true;
            }
            self.blocked_members
                .get(class)
                .map(|members| members.contains(member))
                .unwrap_or(false)
        }
        pub fn class_blacklisted(&self, class: &str) -> bool {
            self.blacklisted_classes.contains(class)
        }
        pub fn class_has_blocked_members(&self, class: &str) -> bool {
            self.blocked_members.get(class).map(|m| !m.is_empty()).unwrap_or(false)
        }
        pub fn cclosure_name_blocked(&self, name: &str) -> bool {
            self.blocked_cclosures.contains(name)
        }
        pub fn lookup_kind(&self, class: &str, member: &str, closure: u64) -> LookupKind {
            if closure != 0 && self.is_closure_tainted(closure) {
                return LookupKind::Tainted;
            }
            if self.blacklisted_classes.contains(class) {
                return LookupKind::BlacklistedClass;
            }
            if self.member_blocked(class, member) {
                return LookupKind::BlockedMember;
            }
            if self.cclosure_name_blocked(member) {
                return LookupKind::BlockedClosure;
            }
            LookupKind::Allowed
        }
    }
}

pub mod threads {
    use std::collections::{HashMap, HashSet};

    #[derive(Clone, Copy, Debug, Default)]
    pub struct Stats {
        pub admitted: u64,
        pub retired: u64,
        pub live: usize,
    }

    #[derive(Default)]
    pub struct Threads {
        live: HashSet<u64>,
        tokens: HashMap<u64, u64>,
        next_token: u64,
        admitted: u64,
        retired: u64,
    }

    impl Threads {
        pub fn admit(&mut self, thread: u64) -> u64 {
            if self.live.insert(thread) {
                self.admitted += 1;
                self.next_token += 1;
                self.tokens.insert(thread, self.next_token);
            }
            self.tokens.get(&thread).copied().unwrap_or(0)
        }
        pub fn retire(&mut self, thread: u64) -> bool {
            if self.live.remove(&thread) {
                self.tokens.remove(&thread);
                self.retired += 1;
                true
            } else {
                false
            }
        }
        pub fn retire_absent(&mut self, present: &HashSet<u64>) -> usize {
            let absent: Vec<u64> =
                self.live.iter().filter(|t| !present.contains(t)).copied().collect();
            let count = absent.len();
            for thread in absent {
                self.retire(thread);
            }
            count
        }
        pub fn token(&self, thread: u64) -> u64 {
            self.tokens.get(&thread).copied().unwrap_or(0)
        }
        pub fn stats(&self) -> Stats {
            Stats { admitted: self.admitted, retired: self.retired, live: self.live.len() }
        }
    }
}

pub mod workspace {
    pub fn dangerous_extension(path: &str) -> bool {
        let lower = path.to_ascii_lowercase();
        let ext = match lower.rsplit('.').next() {
            Some(ext) if ext.len() < lower.len() => ext,
            _ => return false,
        };
        matches!(
            ext,
            "exe" | "dll" | "so" | "dylib" | "sh" | "bat" | "cmd" | "ps1" | "apk" | "dex"
                | "jar" | "com" | "msi" | "elf" | "bin"
        )
    }

    pub fn normalize_path(path: &str) -> Option<String> {
        if path.is_empty() || path.contains('\0') {
            return None;
        }
        let mut parts: Vec<&str> = Vec::new();
        for part in path.split(|c| c == '/' || c == '\\') {
            match part {
                "" | "." => {}
                ".." => {
                    if parts.pop().is_none() {
                        return None;
                    }
                }
                _ => parts.push(part),
            }
        }
        if parts.is_empty() {
            return None;
        }
        Some(parts.join("/"))
    }
}

pub mod crash {
    use std::collections::BTreeMap;
    use std::sync::Mutex;

    #[derive(Default)]
    pub struct Notes {
        fields: BTreeMap<String, String>,
        counts: BTreeMap<String, u64>,
        json: String,
    }

    pub fn append_json_string(out: &mut String, value: &str) {
        out.push('"');
        for c in value.chars() {
            match c {
                '"' => out.push_str("\\\""),
                '\\' => out.push_str("\\\\"),
                '\n' => out.push_str("\\n"),
                '\r' => out.push_str("\\r"),
                '\t' => out.push_str("\\t"),
                c if (c as u32) < 0x20 => {
                    out.push_str(&format!("\\u{:04x}", c as u32));
                }
                c => out.push(c),
            }
        }
        out.push('"');
    }

    impl Notes {
        pub fn store(&mut self, key: &str, value: &str) {
            self.fields.insert(key.to_string(), value.to_string());
            self.rebuild();
        }
        pub fn count(&mut self, key: &str, delta: u64) {
            *self.counts.entry(key.to_string()).or_insert(0) += delta;
            self.rebuild();
        }
        fn rebuild(&mut self) {
            let mut out = String::from("{");
            let mut first = true;
            for (key, value) in &self.fields {
                if !first {
                    out.push(',');
                }
                first = false;
                append_json_string(&mut out, key);
                out.push(':');
                append_json_string(&mut out, value);
            }
            for (key, value) in &self.counts {
                if !first {
                    out.push(',');
                }
                first = false;
                append_json_string(&mut out, key);
                out.push(':');
                out.push_str(&value.to_string());
            }
            out.push('}');
            self.json = out;
        }
        pub fn json(&self) -> &str {
            &self.json
        }
        pub fn format_sidecar(&self) -> String {
            let mut out = String::new();
            for (key, value) in &self.fields {
                out.push_str(key);
                out.push('=');
                out.push_str(value);
                out.push('\n');
            }
            for (key, value) in &self.counts {
                out.push_str(key);
                out.push('=');
                out.push_str(&value.to_string());
                out.push('\n');
            }
            out
        }
    }

    pub fn notes() -> &'static Mutex<Notes> {
        static NOTES: std::sync::OnceLock<Mutex<Notes>> = std::sync::OnceLock::new();
        NOTES.get_or_init(|| Mutex::new(Notes::default()))
    }

    pub fn store(key: &str, value: &str) {
        if let Ok(mut notes) = notes().lock() {
            notes.store(key, value);
        }
    }
}

pub struct Core {
    pub runtime: runtime::Runtime,
    pub actors: actors::system::ActorJobs,
    pub engine_jobs: engine::table::EngineJobs,
    pub addr_table: engine::chunk_context::AddrTable,
    pub proto_set: engine::chunk_context::ProtoSet,
    pub memory_cache: memory::CacheState,
    pub security: security::Security,
    pub threads: threads::Threads,
    pub next_ticket: base::ticket::Ticket,
    pub scheduler_view: u64,
    pub tick_view: u64,
    pub gc_done: u64,
    pub probe_result: i32,
}

impl Default for Core {
    fn default() -> Core {
        Core {
            runtime: runtime::Runtime::default(),
            actors: actors::system::ActorJobs::default(),
            engine_jobs: engine::table::EngineJobs::default(),
            addr_table: engine::chunk_context::AddrTable::default(),
            proto_set: engine::chunk_context::ProtoSet::default(),
            memory_cache: memory::CacheState::default(),
            security: security::Security::default(),
            threads: threads::Threads::default(),
            next_ticket: base::ticket::Ticket(0),
            scheduler_view: 0,
            tick_view: 0,
            gc_done: 0,
            probe_result: 0,
        }
    }
}

impl Core {
    pub fn submit_engine(&mut self, source: Vec<u8>) -> Option<base::ticket::Ticket> {
        if self.runtime.admission != runtime::Admission::Installed {
            return None;
        }
        let ticket = self.next_ticket.next();
        let holder = actors::job::Holder::new(ticket, 0, source);
        self.engine_jobs.submit(holder);
        Some(ticket)
    }

    pub fn plan(&mut self) -> i32 {
        if self.runtime.admission != runtime::Admission::Installed {
            return 0;
        }
        if self.engine_jobs.running_ticket().is_some() {
            return 1;
        }
        if self.engine_jobs.queued_len() > 0 {
            return 2;
        }
        if self.actors.jobs.work_pending() {
            return 3;
        }
        0
    }
}

pub fn core() -> &'static Mutex<Core> {
    static CORE: OnceLock<Mutex<Core>> = OnceLock::new();
    CORE.get_or_init(|| Mutex::new(Core::default()))
}

pub fn with_core<R>(f: impl FnOnce(&mut Core) -> R) -> R {
    let mut guard = core().lock().unwrap_or_else(|e| e.into_inner());
    f(&mut guard)
}

pub fn abort() -> ! {
    std::process::abort()
}

fn read_bytes(ptr: *const u8, len: usize) -> Vec<u8> {
    if ptr.is_null() || len == 0 {
        return Vec::new();
    }
    unsafe { std::slice::from_raw_parts(ptr, len) }.to_vec()
}

fn read_string(ptr: *const u8, len: usize) -> String {
    String::from_utf8_lossy(&read_bytes(ptr, len)).into_owned()
}

fn write_bytes(out: *mut u8, cap: usize, data: &[u8]) -> usize {
    if out.is_null() || cap == 0 {
        return data.len();
    }
    let n = data.len().min(cap);
    unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), out, n) };
    data.len()
}

#[no_mangle]
pub extern "C" fn r747_actor_acknowledge(a: u64) -> i32 {
    with_core(|c| { if c.actors.acknowledged.insert(a) || c.actors.scripts.get(a).is_some() { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_bindings(a: u64) -> u64 {
    with_core(|c| { c.actors.bound_threads.get(&a).copied().unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_actor_channel_event(a: u64, b: u64, ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { if c.actors.channel_event(a, b, read_bytes(ptr, len)) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_channel_free_id(a: u64) -> u64 {
    with_core(|c| { c.actors.channel_free_id(a) })
}

#[no_mangle]
pub extern "C" fn r747_actor_channel_register(a: u64) -> u64 {
    with_core(|c| { c.actors.channel_register(a) })
}

#[no_mangle]
pub extern "C" fn r747_actor_claim(a: u64, b: u64) -> i32 {
    with_core(|c| { c.actors.claims.insert(a, b); 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_destroyed(a: u64) -> i32 {
    with_core(|c| { if c.actors.close(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_enter(a: u64) -> i32 {
    with_core(|c| { c.actors.entered.insert(a); c.actors.observe(a, 0); c.runtime.actor_running = true; 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_env_captured(a: u64) -> i32 {
    with_core(|c| { if c.actors.scripts.set_env_pending(a, false) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_env_request(a: u64) -> i32 {
    with_core(|c| { if c.actors.scripts.set_env_pending(a, true) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_finish_start(a: u64) -> i32 {
    with_core(|c| { if c.actors.jobs.set_stage(base::ticket::Ticket(a), actors::job::Stage::Running) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_glance(_a: u64) -> u64 {
    with_core(|c| { c.actors.publish(); c.actors.glance.generation() })
}

#[no_mangle]
pub extern "C" fn r747_actor_heap_forget(a: u64) -> i32 {
    with_core(|c| { if c.runtime.destroy_heap(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_holder(a: u64) -> u64 {
    with_core(|c| { c.actors.jobs.job_of(a).map(|t| t.0).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_actor_input_done(a: u64) -> i32 {
    with_core(|c| { c.actors.input_done.insert(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_job_of(a: u64) -> u64 {
    with_core(|c| { c.actors.jobs.job_of(a).map(|t| t.0).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_actor_mark_listed(a: u64) -> i32 {
    with_core(|c| { if match c.actors.scripts.get_mut(a) { Some(s) => { s.listed = true; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_observe(a: u64, b: u64) -> i32 {
    with_core(|c| { if c.actors.observe(a, b) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_probe(a: u64) -> i32 {
    with_core(|c| { if c.actors.scripts.get(a).is_some() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_resumed(a: u64) -> i32 {
    with_core(|c| { c.runtime.actor_running = true; if c.actors.entered.contains(&a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_revisit(a: u64) -> i32 {
    with_core(|c| { if c.actors.revisit(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_route(a: u64, b: u64) -> i32 {
    with_core(|c| { if c.actors.channel_event(a, b, Vec::new()) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_script(a: u64) -> u64 {
    with_core(|c| { c.actors.scripts.get(a).map(|s| s.heap).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_actor_set_consumer(a: u64, b: u64) -> i32 {
    with_core(|c| { if match c.actors.scripts.get_mut(a) { Some(s) => { s.consumer = b; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_snapshot() -> u64 {
    with_core(|c| { c.actors.publish(); c.actors.scripts.len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_actor_start(a: u64) -> i32 {
    with_core(|c| { if c.actors.jobs.set_stage(base::ticket::Ticket(a), actors::job::Stage::Starting) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_step(a: u64) -> i32 {
    with_core(|c| { c.runtime.timeline.tick(a, c.runtime.timeline.clock() + 1); 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_submit(a: u64, ptr: *const u8, len: usize) -> u64 {
    with_core(|c| { let ticket = c.next_ticket.next(); c.actors.submit(ticket, a, read_bytes(ptr, len)).0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_submit_thread(a: u64, b: u64, ptr: *const u8, len: usize) -> u64 {
    with_core(|c| { let ticket = c.next_ticket.next(); c.threads.admit(b); c.actors.bound_threads.insert(a, b); c.actors.submit(ticket, a, read_bytes(ptr, len)).0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_take_notices(a: u64, out: *mut u8, cap: usize) -> i32 {
    with_core(|c| { match c.actors.channels.get_mut(&a) { Some(ch) => { let n = ch.notices.len(); if let Some((_, payload)) = ch.notices.first() { write_bytes(out, cap, payload); } ch.notices.clear(); n as i32 } None => -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_take_release(a: u64) -> i32 {
    with_core(|c| { match c.actors.channels.get_mut(&a) { Some(ch) => { let n = ch.releases.len(); ch.releases.clear(); n as i32 } None => -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_take_reply(a: u64, out: *mut u8, cap: usize) -> i32 {
    with_core(|c| { match c.actors.channels.get_mut(&a) { Some(ch) => { let n = ch.replies.len(); if let Some((_, payload)) = ch.replies.first() { write_bytes(out, cap, payload); } ch.replies.clear(); n as i32 } None => -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_threads(a: u64) -> u64 {
    with_core(|c| { c.actors.bound_threads.values().filter(|t| **t == a).count() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_actor_tick_attached(a: u64) -> i32 {
    with_core(|c| { c.actors.tick_attached.insert(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_tick_failed(a: u64) -> i32 {
    with_core(|c| { c.actors.tick_failed.insert(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_actor_ticket_on(a: u64) -> u64 {
    with_core(|c| { c.actors.jobs.stage_of(base::ticket::Ticket(a)).map(|s| s.word()).unwrap_or(u64::MAX) })
}

#[no_mangle]
pub extern "C" fn r747_actor_unbound(a: u64) -> i32 {
    with_core(|c| { if c.actors.bound_threads.remove(&a).is_some() { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_actor_vm_of(a: u64) -> u64 {
    with_core(|c| { c.actors.scripts.get(a).map(|s| s.heap).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_actor_vms() -> u64 {
    with_core(|c| { c.actors.scripts.len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_actor_work_pending() -> i32 {
    with_core(|c| { if c.actors.jobs.work_pending() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_async_begin(a: u64, b: u64, d: u64) -> i32 {
    with_core(|c| { c.runtime.async_slots.begin(a, b, d, true); 0 })
}

#[no_mangle]
pub extern "C" fn r747_async_cancel_next() -> i32 {
    with_core(|c| { c.runtime.async_slots.cancel_next().map(|id| id as i32).unwrap_or(-1) })
}

#[no_mangle]
pub extern "C" fn r747_async_cancel_thread(a: u64) -> i32 {
    with_core(|c| { (c.runtime.async_slots.cancel_thread(a)) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_async_ready(a: u64) -> i32 {
    with_core(|c| { if c.runtime.async_slots.mark_ready(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_async_take_actor(a: u64) -> u64 {
    with_core(|c| { c.runtime.async_slots.take_actor(a).map(|s| s.id).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_async_take_orphan() -> u64 {
    with_core(|c| { c.runtime.async_slots.take_orphan().unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_async_take_ready() -> u64 {
    with_core(|c| { c.runtime.async_slots.take_ready().map(|s| s.id).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_async_take_unpaced() -> u64 {
    with_core(|c| { c.runtime.async_slots.take_unpaced().map(|s| s.id).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_async_waiting() -> u64 {
    with_core(|c| { c.runtime.async_slots.waiting() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_autoexec_next(out: *mut u8, cap: usize) -> i32 {
    with_core(|c| { match c.runtime.autoexec.next() { Some(src) => write_bytes(out, cap, &src) as i32, None => -1 } })
}

#[no_mangle]
pub extern "C" fn r747_autoexec_place_loaded() -> i32 {
    with_core(|c| { (c.runtime.autoexec.place_loaded()) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_autoexec_result(a: i32) -> i32 {
    with_core(|c| { c.runtime.autoexec.result(a) })
}

#[no_mangle]
pub extern "C" fn r747_autoexec_view() -> u64 {
    with_core(|c| { c.runtime.autoexec.pending() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_core_abort() -> ! {
    abort()
}

#[no_mangle]
pub extern "C" fn r747_crash_format_sidecar(out: *mut u8, cap: usize) -> i32 {
    let text = crash::notes().lock().map(|n| n.format_sidecar()).unwrap_or_default(); write_bytes(out, cap, text.as_bytes()) as i32
}

#[no_mangle]
pub extern "C" fn r747_crash_note_build(ptr: *const u8, len: usize) -> i32 {
    crash::store("build", &read_string(ptr, len)); 0
}

#[no_mangle]
pub extern "C" fn r747_crash_note_counts(ptr: *const u8, len: usize, a: u64) -> i32 {
    if let Ok(mut n) = crash::notes().lock() { n.count(&read_string(ptr, len), a); } 0
}

#[no_mangle]
pub extern "C" fn r747_crash_note_job(a: u64) -> i32 {
    crash::store("job", &a.to_string()); 0
}

#[no_mangle]
pub extern "C" fn r747_crash_note_json(out: *mut u8, cap: usize) -> i32 {
    let text = crash::notes().lock().map(|n| n.json().to_string()).unwrap_or_default(); write_bytes(out, cap, text.as_bytes()) as i32
}

#[no_mangle]
pub extern "C" fn r747_crash_note_place(a: u64, b: u64) -> i32 {
    crash::store("place_id", &a.to_string()); crash::store("game_id", &b.to_string()); 0
}

#[no_mangle]
pub extern "C" fn r747_crash_note_roblox(ptr: *const u8, len: usize) -> i32 {
    crash::store("roblox", &read_string(ptr, len)); 0
}

#[no_mangle]
pub extern "C" fn r747_engine_actor_running_word() -> u64 {
    with_core(|c| { if c.runtime.actor_running { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_admission() -> i32 {
    with_core(|c| { c.runtime.admission.word() })
}

#[no_mangle]
pub extern "C" fn r747_engine_async_waiting_word() -> u64 {
    with_core(|c| { c.runtime.async_slots.waiting() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_engine_cancel(a: u64) -> i32 {
    with_core(|c| { if c.engine_jobs.cancel(base::ticket::Ticket(a)) || c.actors.jobs.finish(base::ticket::Ticket(a), actors::job::Stage::Stopped, String::new()) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_count() -> u64 {
    with_core(|c| { c.engine_jobs.stats().submitted })
}

#[no_mangle]
pub extern "C" fn r747_engine_counted(a: u64) -> u64 {
    with_core(|c| { let s = c.engine_jobs.stats(); match a { 0 => s.submitted, 1 => s.finished, 2 => s.failed, 3 => s.faults, 4 => s.queued as u64, _ => s.running as u64 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_drive_foreign(a: u64) -> i32 {
    with_core(|c| { if c.runtime.drive_foreign(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_drive_foreign_word() -> u64 {
    with_core(|c| { if c.runtime.drive_foreign { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_failed(a: u64) -> i32 {
    with_core(|c| { if c.engine_jobs.finish(base::ticket::Ticket(a), false, String::new()) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_fault(a: u64) -> i32 {
    with_core(|c| { if c.engine_jobs.fault(base::ticket::Ticket(a)) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_faults() -> u64 {
    with_core(|c| { c.engine_jobs.stats().faults })
}

#[no_mangle]
pub extern "C" fn r747_engine_gc_done(a: u64) -> i32 {
    with_core(|c| { c.gc_done = a; 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_heap_destroyed(a: u64) -> i32 {
    with_core(|c| { if c.runtime.destroy_heap(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_installed(a: bool) -> i32 {
    with_core(|c| { c.runtime.admission = if a { runtime::Admission::Installed } else { runtime::Admission::Idle }; if a && c.runtime.phase == runtime::SessionPhase::Uninstalled { c.runtime.phase = runtime::SessionPhase::Installing; } 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_job(_a: u64) -> u64 {
    with_core(|c| { c.engine_jobs.running_ticket().map(|t| t.0).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_engine_job_fault(a: u64) -> i32 {
    with_core(|c| { if c.engine_jobs.fault(base::ticket::Ticket(a)) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_engine_jobs() -> u64 {
    with_core(|c| { c.engine_jobs.queued_len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_engine_next_rooted() -> u64 {
    with_core(|c| { c.engine_jobs.next_rooted().unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_engine_plan() -> i32 {
    with_core(|c| { c.plan() })
}

#[no_mangle]
pub extern "C" fn r747_engine_probe_result(a: i32) -> i32 {
    with_core(|c| { c.probe_result = a; a })
}

#[no_mangle]
pub extern "C" fn r747_engine_resume(a: u64) -> i32 {
    with_core(|c| { c.threads.admit(a); c.plan() })
}

#[no_mangle]
pub extern "C" fn r747_engine_root_released(a: u64) -> i32 {
    with_core(|c| { c.engine_jobs.queue_rooted(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_scheduler_view() -> u64 {
    with_core(|c| { c.scheduler_view })
}

#[no_mangle]
pub extern "C" fn r747_engine_selected_global() -> u64 {
    with_core(|c| { c.runtime.selected_global })
}

#[no_mangle]
pub extern "C" fn r747_engine_selected_global_word() -> u64 {
    with_core(|c| { c.runtime.selected_global })
}

#[no_mangle]
pub extern "C" fn r747_engine_session_owner_word() -> u64 {
    with_core(|c| { c.runtime.session_owner })
}

#[no_mangle]
pub extern "C" fn r747_engine_session_phase_word() -> u64 {
    with_core(|c| { c.runtime.phase.word() })
}

#[no_mangle]
pub extern "C" fn r747_engine_set_admission(a: i32) -> i32 {
    with_core(|c| { c.runtime.admission = runtime::Admission::from_word(a); c.runtime.admission.word() })
}

#[no_mangle]
pub extern "C" fn r747_engine_snapshot() -> u64 {
    with_core(|c| { c.engine_jobs.stats().submitted })
}

#[no_mangle]
pub extern "C" fn r747_engine_start() -> i32 {
    with_core(|c| { c.runtime.admission = runtime::Admission::Installed; 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_submit(ptr: *const u8, len: usize) -> bool {
    with_core(|c| { c.submit_engine(read_bytes(ptr, len)).is_some() })
}

#[no_mangle]
pub extern "C" fn r747_engine_take_job(out_ticket: *mut u64, out: *mut u8, cap: usize, out_len: *mut usize) -> bool {
    with_core(|c| { match c.engine_jobs.take_next() { Some(job) => { unsafe { if !out_ticket.is_null() { *out_ticket = job.ticket.0; } if !out_len.is_null() { *out_len = job.source.len(); } } write_bytes(out, cap, &job.source); true } None => false } })
}

#[no_mangle]
pub extern "C" fn r747_engine_tick_attached(a: u64) -> i32 {
    with_core(|c| { c.tick_view = a; 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_tick_ended(a: u64) -> i32 {
    with_core(|c| { c.tick_view = a; c.runtime.actor_running = false; 0 })
}

#[no_mangle]
pub extern "C" fn r747_engine_tick_view() -> u64 {
    with_core(|c| { c.tick_view })
}

#[no_mangle]
pub extern "C" fn r747_engine_turn_ended(a: u64) -> i32 {
    with_core(|c| { if c.engine_jobs.finish(base::ticket::Ticket(a), true, String::new()) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_heap_epoch() -> u64 {
    with_core(|c| { c.runtime.heaps.epoch() })
}

#[no_mangle]
pub extern "C" fn r747_heap_observe(a: u64) -> u64 {
    with_core(|c| { c.runtime.heaps.observe(a) })
}

#[no_mangle]
pub extern "C" fn r747_maps_parser_feed(a: u64, ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { let mut parser = memory::MapsParser::new(); parser.feed(&read_string(ptr, len)); let snap = parser.finish(); let n = snap.ranges().len(); c.memory_cache.refresh_done(snap); let _ = a; n as i32 })
}

#[no_mangle]
pub extern "C" fn r747_maps_parser_finish(a: u64) -> i32 {
    with_core(|c| { let _ = a; if c.memory_cache.snapshot().is_some() { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_maps_parser_free(a: u64) -> i32 {
    with_core(|_c| { let _ = a; 0 })
}

#[no_mangle]
pub extern "C" fn r747_maps_parser_new() -> u64 {
    with_core(|_c| { 1 })
}

#[no_mangle]
pub extern "C" fn r747_memory_cache_get(a: u64, out: *mut u8, cap: usize) -> i32 {
    with_core(|c| { match c.memory_cache.get(a) { Some(v) => { let v = v.to_vec(); write_bytes(out, cap, &v) as i32 } None => -1 } })
}

#[no_mangle]
pub extern "C" fn r747_memory_cache_invalidate(a: u64) -> i32 {
    with_core(|c| { if c.memory_cache.invalidate(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_memory_cache_store(a: u64, ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { c.memory_cache.store(a, read_bytes(ptr, len)); 0 })
}

#[no_mangle]
pub extern "C" fn r747_memory_cache_try_refresh_gate() -> i32 {
    with_core(|c| { if c.memory_cache.try_refresh_gate() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_memory_snapshot_from_ranges(ptr: *const u64, len: usize) -> u64 {
    with_core(|c| { let mut ranges = Vec::new(); if !ptr.is_null() { let raw = unsafe { std::slice::from_raw_parts(ptr, len.saturating_mul(2)) }; for pair in raw.chunks_exact(2) { ranges.push(memory::MemoryRange { start: pair[0], end: pair[1], perms: 0, path: String::new() }); } } let snap = memory::MemorySnapshot::from_ranges(ranges); let n = snap.ranges().len() as u64; c.memory_cache.refresh_done(snap); n })
}

#[no_mangle]
pub extern "C" fn r747_memory_snapshot_release() -> i32 {
    with_core(|c| { if c.memory_cache.invalidate(0) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_memory_snapshot_view() -> u64 {
    with_core(|c| { c.memory_cache.snapshot().map(|s| s.ranges().len() as u64).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_place_leave_begin() -> i32 {
    with_core(|c| { c.runtime.leave_begin(); c.actors.jobs.stop_queued(0); 0 })
}

#[no_mangle]
pub extern "C" fn r747_place_observations() -> u64 {
    with_core(|c| { c.runtime.place_observations.len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_place_observe(a: u64, b: u64) -> i32 {
    with_core(|c| { c.runtime.place_loaded(a, b); 0 })
}

#[no_mangle]
pub extern "C" fn r747_place_view() -> u64 {
    with_core(|c| { c.runtime.place_id })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_contains(a: u64) -> i32 {
    with_core(|c| { if c.proto_set.contains(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_free() -> i32 {
    with_core(|c| { c.proto_set = engine::chunk_context::ProtoSet::new(); 0 })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_insert_batch(ptr: *const u64, len: usize) -> i32 {
    with_core(|c| { if ptr.is_null() { return -1; } let protos = unsafe { std::slice::from_raw_parts(ptr, len) }; c.proto_set.insert_batch(protos) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_len() -> u64 {
    with_core(|c| { c.proto_set.len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_new() -> u64 {
    with_core(|c| { c.proto_set = engine::chunk_context::ProtoSet::new(); 1 })
}

#[no_mangle]
pub extern "C" fn r747_proto_set_retired(a: u64) -> i32 {
    with_core(|c| { if c.proto_set.is_retired(a) { 1 } else if c.proto_set.retire(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_cclosure_name_blocked(ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { if c.security.cclosure_name_blocked(&read_string(ptr, len)) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_class_blacklisted(ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { if c.security.class_blacklisted(&read_string(ptr, len)) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_class_has_blocked_members(ptr: *const u8, len: usize) -> i32 {
    with_core(|c| { if c.security.class_has_blocked_members(&read_string(ptr, len)) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_clear_taints() -> i32 {
    with_core(|c| { c.security.clear_taints(); 0 })
}

#[no_mangle]
pub extern "C" fn r747_security_has_taints() -> i32 {
    with_core(|c| { if c.security.has_taints() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_is_closure_tainted(a: u64) -> i32 {
    with_core(|c| { if c.security.is_closure_tainted(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_is_proto_tainted(a: u64) -> i32 {
    with_core(|c| { if c.security.is_proto_tainted(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_is_thread_tainted(a: u64) -> i32 {
    with_core(|c| { if c.security.is_thread_tainted(a) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_lookup_kind(ptr: *const u8, len: usize, ptr2: *const u8, len2: usize, a: u64) -> i32 {
    with_core(|c| { c.security.lookup_kind(&read_string(ptr, len), &read_string(ptr2, len2), a).word() })
}

#[no_mangle]
pub extern "C" fn r747_security_member_blocked(ptr: *const u8, len: usize, ptr2: *const u8, len2: usize) -> i32 {
    with_core(|c| { if c.security.member_blocked(&read_string(ptr, len), &read_string(ptr2, len2)) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_security_taint_closure(a: u64) -> i32 {
    with_core(|c| { c.security.taint_closure(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_security_taint_proto(a: u64) -> i32 {
    with_core(|c| { c.security.taint_proto(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_security_taint_thread(a: u64) -> i32 {
    with_core(|c| { c.security.taint_thread(a); 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_global() -> u64 {
    with_core(|c| { c.runtime.selected_global })
}

#[no_mangle]
pub extern "C" fn r747_session_installed(a: u64) -> i32 {
    with_core(|c| { c.runtime.session_owner = a; c.runtime.phase = runtime::SessionPhase::Installing; 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_phase() -> u64 {
    with_core(|c| { c.runtime.phase.word() })
}

#[no_mangle]
pub extern "C" fn r747_session_prepare(a: u64) -> i32 {
    with_core(|c| { c.runtime.session_owner = a; c.runtime.phase = runtime::SessionPhase::Prepared; 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_rolled_back() -> i32 {
    with_core(|c| { c.runtime.phase = runtime::SessionPhase::RolledBack; c.engine_jobs.stop_queued_with(0); 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_roots_ready() -> i32 {
    with_core(|c| { c.runtime.phase = runtime::SessionPhase::RootsReady; 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_setup_failed() -> i32 {
    with_core(|c| { c.runtime.phase = runtime::SessionPhase::SetupFailed; c.runtime.admission = runtime::Admission::Failed; 0 })
}

#[no_mangle]
pub extern "C" fn r747_session_view() -> u64 {
    with_core(|c| { c.runtime.phase.word() })
}

#[no_mangle]
pub extern "C" fn r747_socket_access(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.get(a).is_some() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_attach(a: u64, b: u64) -> i32 {
    with_core(|c| { if match c.runtime.sockets.get_mut(a) { Some(s) => { s.heap = b; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_boundary(a: u64, b: u64) -> i32 {
    with_core(|c| { if match c.runtime.sockets.get_mut(a) { Some(s) => { s.boundary = b; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_check(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.get(a).map(|s| s.listening).unwrap_or(false) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_claim(a: u64, b: u64) -> i32 {
    with_core(|c| { let ticket = c.next_ticket.next(); if c.runtime.sockets.claim(a, ticket, b) { ticket.0 as i32 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_close_all() -> i32 {
    with_core(|c| { (c.runtime.sockets.close_all()) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_socket_close_heap(a: u64) -> i32 {
    with_core(|c| { (c.runtime.sockets.close_heap(a)) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_socket_closed(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.close(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_collected(a: u64) -> i32 {
    with_core(|c| { c.runtime.sockets.counters.collected += 1; if c.runtime.sockets.close(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_count() -> u64 {
    with_core(|c| { c.runtime.sockets.count() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_socket_end(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.close(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_forget_waiter(a: u64) -> i32 {
    with_core(|c| { (c.runtime.sockets.forget_waiter(a)) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_socket_listen(a: u64) -> i32 {
    with_core(|c| { if match c.runtime.sockets.get_mut(a) { Some(s) => { s.listening = true; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_listening(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.get(a).map(|s| s.listening).unwrap_or(false) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_live(a: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.get(a).is_some() { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_next_listener() -> u64 {
    with_core(|c| { c.runtime.sockets.next_listener().unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_socket_open(a: u64, b: u64) -> i32 {
    with_core(|c| { if c.runtime.sockets.open(a, b) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_served(a: u64) -> i32 {
    with_core(|c| { c.runtime.sockets.counters.served += 1; if c.runtime.sockets.get(a).is_some() { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_socket_snapshot() -> u64 {
    with_core(|c| { c.runtime.sockets.count() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_socket_unlisten(a: u64) -> i32 {
    with_core(|c| { if match c.runtime.sockets.get_mut(a) { Some(s) => { s.listening = false; true } None => false } { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_teleport_clear() -> i32 {
    with_core(|c| { c.runtime.teleport.clear(); 0 })
}

#[no_mangle]
pub extern "C" fn r747_teleport_live() -> u64 {
    with_core(|c| { c.runtime.teleport.live_len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_teleport_next() -> u64 {
    with_core(|c| { c.runtime.teleport.next().map(|t| t.id).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_teleport_queue(a: u64, b: u64) -> i32 {
    with_core(|c| { c.runtime.teleport.queue(a, b); if c.runtime.teleport.submitting(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_teleport_result(a: u64, code: i32) -> i32 {
    with_core(|c| { if c.runtime.teleport.result(a, code) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_teleport_snapshot() -> u64 {
    with_core(|c| { c.runtime.teleport.queued_len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_threads_admit(a: u64) -> u64 {
    with_core(|c| { c.threads.admit(a) })
}

#[no_mangle]
pub extern "C" fn r747_threads_retire(a: u64) -> i32 {
    with_core(|c| { if c.threads.retire(a) { 0 } else { -1 } })
}

#[no_mangle]
pub extern "C" fn r747_threads_retire_absent(ptr: *const u64, len: usize) -> i32 {
    with_core(|c| { let present: std::collections::HashSet<u64> = if ptr.is_null() { Default::default() } else { unsafe { std::slice::from_raw_parts(ptr, len) }.iter().copied().collect() }; c.threads.retire_absent(&present) as i32 })
}

#[no_mangle]
pub extern "C" fn r747_threads_stats(a: u64) -> u64 {
    with_core(|c| { let s = c.threads.stats(); match a { 0 => s.admitted, 1 => s.retired, _ => s.live as u64 } })
}

#[no_mangle]
pub extern "C" fn r747_threads_token(a: u64) -> u64 {
    with_core(|c| { c.threads.token(a) })
}

#[no_mangle]
pub extern "C" fn r747_timeline_actor(a: u64) -> u64 {
    with_core(|c| { c.runtime.timeline.actor(a).map(|e| e.events).unwrap_or(0) })
}

#[no_mangle]
pub extern "C" fn r747_timeline_duration(a: u64) -> u64 {
    with_core(|c| { c.runtime.timeline.duration(a) })
}

#[no_mangle]
pub extern "C" fn r747_timeline_snapshot() -> u64 {
    with_core(|c| { c.runtime.timeline.snapshot().len() as u64 })
}

#[no_mangle]
pub extern "C" fn r747_workspace_dangerous_extension(ptr: *const u8, len: usize) -> i32 {
    with_core(|_c| { if workspace::dangerous_extension(&read_string(ptr, len)) { 1 } else { 0 } })
}

#[no_mangle]
pub extern "C" fn r747_workspace_normalize_path(ptr: *const u8, len: usize, out: *mut u8, cap: usize) -> i32 {
    with_core(|_c| { match workspace::normalize_path(&read_string(ptr, len)) { Some(p) => write_bytes(out, cap, p.as_bytes()) as i32, None => -1 } })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn engine_submit_requires_install() {
        let mut core = Core::default();
        assert!(core.submit_engine(b"print(1)".to_vec()).is_none());
        core.runtime.admission = runtime::Admission::Installed;
        let ticket = core.submit_engine(b"print(1)".to_vec()).unwrap();
        assert_eq!(core.plan(), 2);
        let job = core.engine_jobs.take_next().unwrap();
        assert_eq!(job.ticket, ticket);
        assert_eq!(job.source, b"print(1)".to_vec());
        assert!(core.engine_jobs.finish(ticket, true, "completed".to_string()));
        assert_eq!(core.engine_jobs.stats().finished, 1);
    }

    #[test]
    fn actor_job_lifecycle() {
        let mut core = Core::default();
        let ticket = core.next_ticket.next();
        core.actors.submit(ticket, 7, b"return 1".to_vec());
        assert!(core.actors.jobs.work_pending());
        assert_eq!(core.actors.jobs.job_of(7), Some(ticket));
        let holder = core.actors.jobs.take_next().unwrap();
        assert_eq!(holder.stage, actors::job::Stage::Starting);
        assert!(core.actors.finish(ticket, true, "completed".to_string()));
        assert_eq!(
            core.actors.jobs.stage_of(ticket),
            Some(actors::job::Stage::Finished)
        );
        assert!(core.actors.close(7));
    }

    #[test]
    fn memory_snapshot_merges_and_finds() {
        let snap = memory::MemorySnapshot::from_ranges(vec![
            memory::MemoryRange { start: 0x2000, end: 0x3000, perms: 5, path: "/lib.so".into() },
            memory::MemoryRange { start: 0x1000, end: 0x2000, perms: 5, path: "/lib.so".into() },
            memory::MemoryRange { start: 0x8000, end: 0x9000, perms: 1, path: "[heap]".into() },
        ]);
        assert_eq!(snap.ranges().len(), 2);
        assert_eq!(snap.find(0x2500).unwrap().start, 0x1000);
        assert!(snap.find(0x4000).is_none());
    }

    #[test]
    fn maps_parser_reads_proc_maps() {
        let mut parser = memory::MapsParser::new();
        parser.feed("00400000-00452000 r-xp 00000000 08:02 173521 /usr/bin/dbus-daemon\n");
        parser.feed("00652000-00653000 r--p 00052000 08:02 173521 /usr/bin/dbus-daemon\n");
        let snap = parser.finish();
        assert_eq!(snap.ranges().len(), 2);
        assert_eq!(snap.ranges()[0].perms, 5);
        assert_eq!(snap.ranges()[0].path, "/usr/bin/dbus-daemon");
    }

    #[test]
    fn workspace_paths_are_confined() {
        assert_eq!(workspace::normalize_path("a/b/../c.lua").unwrap(), "a/c.lua");
        assert!(workspace::normalize_path("../escape.lua").is_none());
        assert!(workspace::dangerous_extension("payload.EXE"));
        assert!(!workspace::dangerous_extension("script.lua"));
    }

    #[test]
    fn security_taint_and_lookup() {
        let mut security = security::Security::default();
        security.taint_closure(42);
        assert!(security.is_closure_tainted(42));
        assert_eq!(
            security.lookup_kind("HttpService", "GetAsync", 42),
            security::LookupKind::Tainted
        );
        security.blacklist_class("DataModel");
        assert!(security.member_blocked("DataModel", "HttpGet"));
        security.clear_taints();
        assert!(!security.has_taints());
    }

    #[test]
    fn socket_claim_and_close_heap() {
        let mut core = Core::default();
        assert!(core.runtime.sockets.open(1, 99));
        assert!(core.runtime.sockets.open(2, 99));
        assert!(core.runtime.sockets.claim(1, base::ticket::Ticket(5), 99));
        assert_eq!(core.runtime.sockets.close_heap(99), 2);
        assert_eq!(core.runtime.sockets.count(), 0);
    }
}
// recovered by kame_v1
