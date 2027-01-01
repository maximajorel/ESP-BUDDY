// Descubrimiento del Buddy por mDNS (DNS-SD) en la red local.
//
// El equipo anuncia `_espbuddy._tcp.local` en el puerto 80 con TXT `name` y
// `mac` (ver esp32_gadget/buddy_mdns.h). Esta capa no suma crates: manda una
// consulta PTR con el bit QU (respuesta unicast al puerto efímero de este
// socket) a 224.0.0.251:5353 y lee las respuestas hasta agotar el tiempo.
//
// El parseo del paquete DNS está separado del socket y tiene tests con paquetes
// armados a mano, porque el equipo real no está en cada `cargo test`.

use std::collections::{HashMap, HashSet};
use std::io::{ErrorKind, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4, TcpStream, UdpSocket};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::mpsc;
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

use serde::Serialize;
use serde_json::Value;
use socket2::{Domain, Protocol, Socket, Type};

pub const SERVICE: &str = "_espbuddy._tcp.local";
pub const MDNS_ADDR: Ipv4Addr = Ipv4Addr::new(224, 0, 0, 251);
pub const MDNS_PORT: u16 = 5353;
pub const DEFAULT_TIMEOUT_MS: u64 = 2200;

/// Tope de candidatos por prefijo privado: una /24 tiene 254 hosts útiles.
const MAX_HOSTS_PER_PREFIX: usize = 254;
/// Tope global del sondeo para que una tabla de rutas larga no lo haga eterno.
const MAX_SCAN_HOSTS: usize = 1024;
const SCAN_WORKERS: usize = 128;
const PROBE_CONNECT_TIMEOUT: Duration = Duration::from_millis(350);
const PROBE_IO_TIMEOUT: Duration = Duration::from_millis(350);
const MAX_STATUS_BYTES: usize = 64 * 1024;

/// Un equipo encontrado en la LAN, con lo que el wizard muestra en la fila.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct DiscoveredBuddy {
    pub name: String,
    pub host: String,
    pub port: u16,
    pub mac: String,
}

fn push_label(out: &mut Vec<u8>, label: &str) {
    out.push(label.len() as u8);
    out.extend_from_slice(label.as_bytes());
}

/// Consulta PTR por `_espbuddy._tcp.local` con QCLASS = IN | QU (0x8001): el
/// responder mDNS contesta por unicast al puerto efímero de este socket, así no
/// hace falta escuchar el 5353 (ocupado por el responder mDNS de Windows).
pub fn build_query() -> Vec<u8> {
    let mut q = Vec::with_capacity(48);
    // ID 0, flags 0, QDCOUNT 1, AN/NS/AR 0.
    q.extend_from_slice(&[0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
    for label in SERVICE.split('.') {
        push_label(&mut q, label);
    }
    q.push(0);
    q.extend_from_slice(&[0, 12, 0x80, 0x01]); // PTR, IN + QU
    q
}

/// Lee un nombre DNS con compresión. Devuelve el nombre (labels unidos por `.`,
/// sin punto final) y el offset que sigue al nombre en el flujo original.
fn read_name(buf: &[u8], start: usize) -> Option<(String, usize)> {
    let mut labels: Vec<String> = Vec::new();
    let mut pos = start;
    let mut next: Option<usize> = None;
    let mut jumps = 0usize;
    loop {
        if pos >= buf.len() {
            return None;
        }
        let len = buf[pos];
        if len == 0 {
            pos += 1;
            break;
        }
        if len & 0xC0 == 0xC0 {
            if pos + 1 >= buf.len() {
                return None;
            }
            let ptr = (((len & 0x3F) as usize) << 8) | buf[pos + 1] as usize;
            if next.is_none() {
                next = Some(pos + 2);
            }
            jumps += 1;
            if jumps > 32 || ptr >= buf.len() {
                return None;
            }
            pos = ptr;
            continue;
        }
        if len & 0xC0 != 0 {
            return None; // tipo de label reservado
        }
        let end = pos + 1 + len as usize;
        if end > buf.len() {
            return None;
        }
        labels.push(String::from_utf8_lossy(&buf[pos + 1..end]).to_string());
        pos = end;
    }
    Some((labels.join("."), next.unwrap_or(pos)))
}

/// Lo que junta el parseo mientras llegan los paquetes: los registros de una
/// misma instancia pueden venir repartidos en respuestas distintas.
#[derive(Debug, Default)]
pub struct Accum {
    ptr: Vec<String>,
    srv: HashMap<String, (String, u16)>,
    txt: HashMap<String, HashMap<String, String>>,
    a: HashMap<String, Ipv4Addr>,
}

/// Parsea un paquete DNS y suma sus registros al acumulador. Nunca entra en
/// pánico ni se sale del buffer: un paquete roto o truncado se ignora.
pub fn parse_packet(buf: &[u8], acc: &mut Accum) {
    if buf.len() < 12 {
        return;
    }
    let qd = u16::from_be_bytes([buf[4], buf[5]]) as usize;
    let an = u16::from_be_bytes([buf[6], buf[7]]) as usize;
    let ns = u16::from_be_bytes([buf[8], buf[9]]) as usize;
    let ar = u16::from_be_bytes([buf[10], buf[11]]) as usize;
    let mut pos = 12usize;
    for _ in 0..qd {
        let Some((_, next)) = read_name(buf, pos) else {
            return;
        };
        pos = next + 4;
        if pos > buf.len() {
            return;
        }
    }
    let total = an.saturating_add(ns).saturating_add(ar);
    for _ in 0..total {
        let Some((owner, next)) = read_name(buf, pos) else {
            return;
        };
        pos = next;
        if pos + 10 > buf.len() {
            return;
        }
        let rtype = u16::from_be_bytes([buf[pos], buf[pos + 1]]);
        let rdlen = u16::from_be_bytes([buf[pos + 8], buf[pos + 9]]) as usize;
        pos += 10;
        if pos + rdlen > buf.len() {
            return;
        }
        let rd = pos;
        let owner_l = owner.to_lowercase();
        match rtype {
            12 => {
                // PTR: dueño = el servicio, rdata = la instancia.
                if let Some((instance, _)) = read_name(buf, rd) {
                    if owner_l == SERVICE {
                        acc.ptr.push(instance.to_lowercase());
                    }
                }
            }
            33 => {
                // SRV: prioridad(2) peso(2) puerto(2) target(name).
                if rdlen >= 7 {
                    let port = u16::from_be_bytes([buf[rd + 4], buf[rd + 5]]);
                    if let Some((target, _)) = read_name(buf, rd + 6) {
                        acc.srv
                            .insert(owner_l, (target.to_lowercase(), port));
                    }
                }
            }
            16 => {
                // TXT: una o más cadenas key=value con prefijo de largo.
                let mut kvs = HashMap::new();
                let mut p = rd;
                let end = rd + rdlen;
                while p < end {
                    let l = buf[p] as usize;
                    p += 1;
                    if p + l > end {
                        break;
                    }
                    let s = String::from_utf8_lossy(&buf[p..p + l]).to_string();
                    p += l;
                    if let Some((k, v)) = s.split_once('=') {
                        kvs.insert(k.to_lowercase(), v.to_string());
                    } else if !s.is_empty() {
                        kvs.insert(s.to_lowercase(), String::new());
                    }
                }
                acc.txt.entry(owner_l).or_default().extend(kvs);
            }
            1 => {
                if rdlen == 4 {
                    let ip = Ipv4Addr::new(buf[rd], buf[rd + 1], buf[rd + 2], buf[rd + 3]);
                    acc.a.insert(owner_l, ip);
                }
            }
            _ => {}
        }
        pos = rd + rdlen;
    }
}

/// Arma la lista final con las instancias completas (SRV + A). El nombre y la
/// MAC salen del TXT; si el TXT no está, el nombre es la primera etiqueta de la
/// instancia y la MAC queda vacía en vez de inventada.
pub fn assemble(acc: &Accum) -> Vec<DiscoveredBuddy> {
    let suffix = format!(".{SERVICE}");
    let mut instances: Vec<&String> = acc.srv.keys().collect();
    instances.sort();
    let mut out: Vec<DiscoveredBuddy> = Vec::new();
    for instance in instances {
        if !instance.ends_with(&suffix) {
            continue;
        }
        let Some((target, port)) = acc.srv.get(instance) else {
            continue;
        };
        let Some(ip) = acc.a.get(target) else {
            continue;
        };
        let txt = acc.txt.get(instance);
        let name = txt
            .and_then(|t| t.get("name"))
            .filter(|s| !s.is_empty())
            .cloned()
            .unwrap_or_else(|| {
                instance
                    .split('.')
                    .next()
                    .unwrap_or(instance.as_str())
                    .to_string()
            });
        let mac = txt.and_then(|t| t.get("mac")).cloned().unwrap_or_default();
        let host = ip.to_string();
        if out.iter().any(|b| b.host == host && b.port == *port) {
            continue;
        }
        out.push(DiscoveredBuddy {
            name,
            host,
            port: *port,
            mac,
        });
    }
    out.sort_by(|a, b| a.name.cmp(&b.name).then(a.host.cmp(&b.host)));
    out
}

/// Un prefijo de la tabla de rutas IPv4, tal como lo devuelve el sistema.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RoutePrefix {
    pub dest: Ipv4Addr,
    pub prefix_len: u8,
}

fn is_rfc1918(ip: Ipv4Addr) -> bool {
    let [a, b, _, _] = ip.octets();
    a == 10 || (a == 172 && (16..=31).contains(&b)) || (a == 192 && b == 168)
}

fn prefix_mask(prefix_len: u8) -> u32 {
    if prefix_len == 0 {
        0
    } else if prefix_len >= 32 {
        u32::MAX
    } else {
        u32::MAX << (32 - prefix_len)
    }
}

/// Convierte rutas del sistema en IPv4 candidatas para el sondeo unicast.
///
/// Sólo entran prefijos RFC1918 con longitud >= /24: así quedan adentro la red
/// local y las rutas de subnet router de Tailscale (p. ej. 192.168.100.0/24),
/// pero no los rangos públicos ni el CGNAT 100.64/10. La red y el broadcast se
/// excluyen para prefijos < /31, las IPs propias no se sondean y el resultado
/// se corta en `max_total`.
pub fn candidate_hosts(
    routes: &[RoutePrefix],
    self_ips: &[Ipv4Addr],
    max_total: usize,
) -> Vec<Ipv4Addr> {
    let mut out: Vec<Ipv4Addr> = Vec::new();
    let mut seen: HashSet<Ipv4Addr> = HashSet::new();
    for route in routes {
        let len = route.prefix_len;
        if !(24..=32).contains(&len) {
            continue;
        }
        let base = u32::from(route.dest) & prefix_mask(len);
        if !is_rfc1918(Ipv4Addr::from(base)) {
            continue;
        }
        let host_count: u64 = 1u64 << (32 - len);
        let (first, last) = if len <= 30 {
            (base as u64 + 1, base as u64 + host_count - 2)
        } else if len == 31 {
            (base as u64, base as u64 + 1)
        } else {
            (base as u64, base as u64)
        };
        let mut generated = 0usize;
        let mut current = first;
        while current <= last && generated < MAX_HOSTS_PER_PREFIX {
            let ip = Ipv4Addr::from(current as u32);
            current += 1;
            generated += 1;
            if self_ips.contains(&ip) || !seen.insert(ip) {
                continue;
            }
            out.push(ip);
            if out.len() >= max_total {
                return out;
            }
        }
    }
    out
}

/// Los últimos tres bytes de un MAC en texto, sin importar separadores.
fn last_three_mac_bytes(raw: &str) -> Option<[u8; 3]> {
    let hex: Vec<u8> = raw.bytes().filter(|b| b.is_ascii_hexdigit()).collect();
    if hex.len() < 6 {
        return None;
    }
    let tail = &hex[hex.len() - 6..];
    let mut out = [0u8; 3];
    for i in 0..3 {
        let hi = (tail[2 * i] as char).to_digit(16)? as u8;
        let lo = (tail[2 * i + 1] as char).to_digit(16)? as u8;
        out[i] = (hi << 4) | lo;
    }
    Some(out)
}

fn format_mac_tail(bytes: [u8; 3]) -> String {
    format!("{:02X}:{:02X}:{:02X}", bytes[0], bytes[1], bytes[2])
}

/// Arma un Buddy desde el JSON de `GET /api/status`. Acepta sólo equipos con
/// `firmware == "esp32-gadget"` y `sta.connected` distinto de `false`.
pub fn parse_status_buddy(
    body: &str,
    probe_host: &str,
    port: u16,
) -> Option<DiscoveredBuddy> {
    let doc: Value = serde_json::from_str(body).ok()?;
    if doc.get("firmware").and_then(Value::as_str) != Some("esp32-gadget") {
        return None;
    }
    let sta = doc.get("sta");
    if sta
        .and_then(|s| s.get("connected"))
        .and_then(Value::as_bool)
        == Some(false)
    {
        return None;
    }
    let sta_ip = sta
        .and_then(|s| s.get("ip"))
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim();
    let host = if sta_ip.is_empty() {
        probe_host.to_string()
    } else {
        sta_ip.to_string()
    };
    let raw_mac = sta
        .and_then(|s| s.get("mac"))
        .and_then(Value::as_str)
        .unwrap_or("");
    let tail = last_three_mac_bytes(raw_mac);
    let mac = tail.map(format_mac_tail).unwrap_or_default();
    let ap_ssid = doc
        .get("ap")
        .and_then(|a| a.get("ssid"))
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim();
    let name = if !ap_ssid.is_empty() {
        ap_ssid.to_string()
    } else if let Some(bytes) = tail {
        format!(
            "ESP32-GADGET-{:02X}{:02X}{:02X}",
            bytes[0], bytes[1], bytes[2]
        )
    } else {
        "ESP32-GADGET".to_string()
    };
    Some(DiscoveredBuddy {
        name,
        host,
        port,
        mac,
    })
}

fn find_header_end(raw: &[u8]) -> Option<usize> {
    raw.windows(4).position(|w| w == b"\r\n\r\n")
}

fn body_complete(headers: &[u8], body: &[u8]) -> bool {
    let text = String::from_utf8_lossy(headers);
    for line in text.lines() {
        if let Some((key, value)) = line.split_once(':') {
            if key.trim().eq_ignore_ascii_case("content-length") {
                if let Ok(len) = value.trim().parse::<usize>() {
                    return body.len() >= len;
                }
            }
        }
    }
    false
}

/// Prueba una IPv4:puerto con un `GET /api/status` HTTP/1.1 pelado. Sirve para
/// el sondeo de subredes y también para el último equipo guardado (que puede
/// usar otro puerto). Un timeout o una respuesta ajena devuelve `None`.
pub fn probe_host(
    host: &str,
    port: u16,
    connect_timeout: Duration,
    io_timeout: Duration,
) -> Option<DiscoveredBuddy> {
    let ip: Ipv4Addr = host.parse().ok()?;
    let addr = SocketAddr::from((ip, port));
    let mut stream = TcpStream::connect_timeout(&addr, connect_timeout).ok()?;
    let _ = stream.set_read_timeout(Some(io_timeout));
    let _ = stream.set_write_timeout(Some(io_timeout));
    let request = format!(
        "GET /api/status HTTP/1.1\r\nHost: {host}:{port}\r\nConnection: close\r\n\r\n"
    );
    stream.write_all(request.as_bytes()).ok()?;
    let mut raw: Vec<u8> = Vec::with_capacity(1024);
    let mut chunk = [0u8; 2048];
    loop {
        match stream.read(&mut chunk) {
            Ok(0) => break,
            Ok(n) => {
                raw.extend_from_slice(&chunk[..n]);
                if let Some(pos) = find_header_end(&raw) {
                    if body_complete(&raw[..pos], &raw[pos + 4..]) {
                        break;
                    }
                }
                if raw.len() > MAX_STATUS_BYTES {
                    break;
                }
            }
            Err(err) if err.kind() == ErrorKind::Interrupted => continue,
            Err(_) => break,
        }
    }
    let pos = find_header_end(&raw)?;
    let body = String::from_utf8_lossy(&raw[pos + 4..]);
    parse_status_buddy(&body, host, port)
}

/// Abre un socket UDP por interfaz con `IP_MULTICAST_IF` fijado a su IPv4. Sin
/// eso Windows manda el multicast por la interfaz por defecto (Tailscale) y la
/// consulta nunca llega al Wi-Fi donde está la placa.
fn mdns_socket_for(interface: &Ipv4Addr) -> Option<UdpSocket> {
    let socket = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP)).ok()?;
    socket.set_multicast_if_v4(interface).ok()?;
    let bind_addr = SocketAddr::from((Ipv4Addr::UNSPECIFIED, 0));
    socket.bind(&bind_addr.into()).ok()?;
    let std_socket: UdpSocket = socket.into();
    std_socket.set_nonblocking(true).ok()?;
    Some(std_socket)
}

fn mdns_sockets() -> Vec<UdpSocket> {
    let mut sockets: Vec<UdpSocket> = local_ipv4_interfaces()
        .into_iter()
        .filter_map(|ip| mdns_socket_for(&ip))
        .collect();
    if sockets.is_empty() {
        // Sin interfaces enumerables (o si todas fallaron), se conserva el
        // comportamiento viejo: un socket no ligado a una interfaz puntual.
        if let Ok(sock) = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)) {
            let _ = sock.set_nonblocking(true);
            sockets.push(sock);
        }
    }
    sockets
}

/// mDNS por todas las interfaces locales hasta el deadline, con reenvío a mitad
/// de camino por si la primera consulta se perdió en una red inalámbrica ocupada.
fn discover_mdns(deadline: Instant) -> Vec<DiscoveredBuddy> {
    let sockets = mdns_sockets();
    if sockets.is_empty() {
        return Vec::new();
    }
    let query = build_query();
    let dest = SocketAddrV4::new(MDNS_ADDR, MDNS_PORT);
    let start = Instant::now();
    let total = deadline.saturating_duration_since(start);
    if total.is_zero() {
        return Vec::new();
    }
    for sock in &sockets {
        let _ = sock.send_to(&query, dest);
    }
    let mut resent = false;
    let mut acc = Accum::default();
    let mut buf = [0u8; 4096];
    loop {
        let now = Instant::now();
        if now >= deadline {
            break;
        }
        let elapsed = now.saturating_duration_since(start);
        if !resent && elapsed >= total / 2 {
            resent = true;
            for sock in &sockets {
                let _ = sock.send_to(&query, dest);
            }
        }
        let mut got_any = false;
        for sock in &sockets {
            loop {
                match sock.recv_from(&mut buf) {
                    Ok((n, _)) => {
                        parse_packet(&buf[..n], &mut acc);
                        got_any = true;
                    }
                    Err(err) if err.kind() == ErrorKind::WouldBlock => break,
                    Err(_) => break,
                }
            }
        }
        if !got_any {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                break;
            }
            thread::sleep(remaining.min(Duration::from_millis(10)));
        }
    }
    assemble(&acc)
}

#[cfg(windows)]
fn ipv4_from_in_addr(addr: &windows_sys::Win32::Networking::WinSock::IN_ADDR) -> Ipv4Addr {
    let bytes = unsafe { addr.S_un.S_un_b };
    Ipv4Addr::new(bytes.s_b1, bytes.s_b2, bytes.s_b3, bytes.s_b4)
}

#[cfg(windows)]
fn local_ipv4_interfaces() -> Vec<Ipv4Addr> {
    use windows_sys::Win32::Foundation::{ERROR_BUFFER_OVERFLOW, ERROR_SUCCESS};
    use windows_sys::Win32::NetworkManagement::IpHelper::{
        GetAdaptersAddresses, GAA_FLAG_SKIP_ANYCAST, GAA_FLAG_SKIP_DNS_SERVER,
        GAA_FLAG_SKIP_MULTICAST, IP_ADAPTER_ADDRESSES_LH,
    };
    use windows_sys::Win32::NetworkManagement::Ndis::IfOperStatusUp;
    use windows_sys::Win32::Networking::WinSock::{AF_INET, SOCKADDR_IN};

    // La API puede pedir más buffer entre llamadas (ERROR_BUFFER_OVERFLOW).
    let mut size: u32 = 16 * 1024;
    let mut buf: Vec<u8> = Vec::new();
    let mut ok = false;
    for _ in 0..8 {
        buf.resize(size as usize, 0);
        let ret = unsafe {
            GetAdaptersAddresses(
                AF_INET as u32,
                GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                std::ptr::null(),
                buf.as_mut_ptr() as *mut IP_ADAPTER_ADDRESSES_LH,
                &mut size,
            )
        };
        if ret == ERROR_SUCCESS {
            ok = true;
            break;
        }
        if ret != ERROR_BUFFER_OVERFLOW || size == 0 || size as usize > 4 * 1024 * 1024 {
            return Vec::new();
        }
    }
    if !ok {
        return Vec::new();
    }

    let mut out: Vec<Ipv4Addr> = Vec::new();
    let mut current = buf.as_ptr() as *const IP_ADAPTER_ADDRESSES_LH;
    unsafe {
        while !current.is_null() {
            let adapter = &*current;
            if adapter.OperStatus == IfOperStatusUp {
                let mut unicast = adapter.FirstUnicastAddress;
                while !unicast.is_null() {
                    let entry = &*unicast;
                    if !entry.Address.lpSockaddr.is_null()
                        && entry.Address.iSockaddrLength as usize
                            >= std::mem::size_of::<SOCKADDR_IN>()
                    {
                        let sa = &*(entry.Address.lpSockaddr as *const SOCKADDR_IN);
                        if sa.sin_family == AF_INET {
                            let ip = ipv4_from_in_addr(&sa.sin_addr);
                            if !ip.is_loopback() && !ip.is_unspecified() && !out.contains(&ip) {
                                out.push(ip);
                            }
                        }
                    }
                    unicast = entry.Next;
                }
            }
            current = adapter.Next;
        }
    }
    out
}

#[cfg(not(windows))]
fn local_ipv4_interfaces() -> Vec<Ipv4Addr> {
    Vec::new()
}

#[cfg(windows)]
fn ipv4_routes() -> Vec<RoutePrefix> {
    use windows_sys::Win32::Foundation::ERROR_SUCCESS;
    use windows_sys::Win32::NetworkManagement::IpHelper::{
        FreeMibTable, GetIpForwardTable2, MIB_IPFORWARD_TABLE2,
    };
    use windows_sys::Win32::Networking::WinSock::AF_INET;

    unsafe {
        let mut table: *mut MIB_IPFORWARD_TABLE2 = std::ptr::null_mut();
        if GetIpForwardTable2(AF_INET, &mut table) != ERROR_SUCCESS || table.is_null() {
            return Vec::new();
        }
        let count = (*table).NumEntries as usize;
        let rows = std::slice::from_raw_parts((*table).Table.as_ptr(), count);
        let mut out = Vec::with_capacity(count);
        for row in rows {
            let prefix = &row.DestinationPrefix;
            if prefix.Prefix.si_family != AF_INET {
                continue;
            }
            let dest = ipv4_from_in_addr(&prefix.Prefix.Ipv4.sin_addr);
            out.push(RoutePrefix {
                dest,
                prefix_len: prefix.PrefixLength,
            });
        }
        FreeMibTable(table as *const core::ffi::c_void);
        out
    }
}

#[cfg(not(windows))]
fn ipv4_routes() -> Vec<RoutePrefix> {
    Vec::new()
}

enum ScanMsg {
    Found(DiscoveredBuddy),
    Done,
}

/// Sondea en paralelo los hosts candidatos. El coordinador corta en el deadline
/// y devuelve lo encontrado hasta ahí (parciales incluidos).
fn scan_routes(deadline: Instant) -> Vec<DiscoveredBuddy> {
    let routes = ipv4_routes();
    if routes.is_empty() {
        return Vec::new();
    }
    let self_ips = local_ipv4_interfaces();
    let hosts = candidate_hosts(&routes, &self_ips, MAX_SCAN_HOSTS);
    if hosts.is_empty() {
        return Vec::new();
    }
    let hosts = Arc::new(hosts);
    let next = Arc::new(AtomicUsize::new(0));
    let workers = SCAN_WORKERS.min(hosts.len());
    let (tx, rx) = mpsc::channel::<ScanMsg>();
    for _ in 0..workers {
        let hosts = Arc::clone(&hosts);
        let next = Arc::clone(&next);
        let tx = tx.clone();
        thread::spawn(move || {
            loop {
                if Instant::now() >= deadline {
                    break;
                }
                let index = next.fetch_add(1, Ordering::Relaxed);
                let Some(ip) = hosts.get(index) else {
                    break;
                };
                let host = ip.to_string();
                if let Some(buddy) =
                    probe_host(&host, 80, PROBE_CONNECT_TIMEOUT, PROBE_IO_TIMEOUT)
                {
                    if Instant::now() <= deadline {
                        let _ = tx.send(ScanMsg::Found(buddy));
                    }
                }
            }
            let _ = tx.send(ScanMsg::Done);
        });
    }
    drop(tx);
    let mut found = Vec::new();
    let mut done = 0usize;
    while done < workers {
        let now = Instant::now();
        if now >= deadline {
            break;
        }
        match rx.recv_timeout(deadline.saturating_duration_since(now)) {
            Ok(ScanMsg::Found(buddy)) => found.push(buddy),
            Ok(ScanMsg::Done) => done += 1,
            Err(mpsc::RecvTimeoutError::Timeout) => break,
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    found
}

/// Une las tres fuentes, deduplica por host+puerto (gana la primera: guardado,
/// mDNS, sondeo) y ordena de forma determinista por nombre y host.
pub fn merge_buddies(
    saved: Option<DiscoveredBuddy>,
    mdns: Vec<DiscoveredBuddy>,
    scan: Vec<DiscoveredBuddy>,
) -> Vec<DiscoveredBuddy> {
    let mut out: Vec<DiscoveredBuddy> = Vec::new();
    let mut seen: HashSet<(String, u16)> = HashSet::new();
    for buddy in saved.into_iter().chain(mdns).chain(scan) {
        if seen.insert((buddy.host.clone(), buddy.port)) {
            out.push(buddy);
        }
    }
    out.sort_by(|a, b| {
        a.name
            .cmp(&b.name)
            .then_with(|| a.host.cmp(&b.host))
            .then_with(|| a.port.cmp(&b.port))
    });
    out
}

enum DiscoverMsg {
    Saved(Option<DiscoveredBuddy>),
    Mdns(Vec<DiscoveredBuddy>),
    Scan(Vec<DiscoveredBuddy>),
}

/// Descubrimiento completo (S6): mDNS por cada interfaz, sondeo unicast de las
/// rutas privadas alcanzables y, si hay una conexión guardada, ese host:puerto.
/// Todo corre en paralelo y la función vuelve a más tardar en `timeout`.
pub fn discover_with_saved(
    timeout: Duration,
    saved: Option<(String, u16)>,
) -> Vec<DiscoveredBuddy> {
    let deadline = Instant::now() + timeout;
    let (tx, rx) = mpsc::channel::<DiscoverMsg>();
    let mut expected = 2usize;

    {
        let tx_mdns = tx.clone();
        thread::spawn(move || {
            let _ = tx_mdns.send(DiscoverMsg::Mdns(discover_mdns(deadline)));
        });
    }
    {
        let tx_scan = tx.clone();
        thread::spawn(move || {
            let _ = tx_scan.send(DiscoverMsg::Scan(scan_routes(deadline)));
        });
    }
    if let Some((host, port)) = saved {
        expected = 3;
        let tx_saved = tx.clone();
        thread::spawn(move || {
            let remaining = deadline.saturating_duration_since(Instant::now());
            let connect = PROBE_CONNECT_TIMEOUT.min(remaining);
            let io = PROBE_IO_TIMEOUT.min(remaining);
            let found = if connect.is_zero() || io.is_zero() {
                None
            } else {
                probe_host(&host, port, connect, io)
            };
            let _ = tx_saved.send(DiscoverMsg::Saved(found));
        });
    }
    drop(tx);

    let mut mdns = Vec::new();
    let mut scan = Vec::new();
    let mut saved_buddy = None;
    let mut received = 0usize;
    while received < expected {
        let now = Instant::now();
        if now >= deadline {
            break;
        }
        match rx.recv_timeout(deadline.saturating_duration_since(now)) {
            Ok(DiscoverMsg::Mdns(buddies)) => {
                mdns = buddies;
                received += 1;
            }
            Ok(DiscoverMsg::Scan(buddies)) => {
                scan = buddies;
                received += 1;
            }
            Ok(DiscoverMsg::Saved(buddy)) => {
                saved_buddy = buddy;
                received += 1;
            }
            Err(mpsc::RecvTimeoutError::Timeout) => break,
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    merge_buddies(saved_buddy, mdns, scan)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn encode_name(out: &mut Vec<u8>, name: &str) {
        for label in name.split('.') {
            push_label(out, label);
        }
        out.push(0);
    }

    fn rr(out: &mut Vec<u8>, owner: &str, rtype: u16, rdata: &[u8]) {
        encode_name(out, owner);
        out.extend_from_slice(&rtype.to_be_bytes());
        out.extend_from_slice(&[0x00, 0x01]); // IN
        out.extend_from_slice(&[0, 0, 0, 120]); // TTL
        out.extend_from_slice(&(rdata.len() as u16).to_be_bytes());
        out.extend_from_slice(rdata);
    }

    fn response(answers: &[u8], count: u16) -> Vec<u8> {
        let mut p = Vec::new();
        p.extend_from_slice(&[0, 0, 0x84, 0x00]);
        p.extend_from_slice(&0u16.to_be_bytes()); // QD
        p.extend_from_slice(&count.to_be_bytes()); // AN
        p.extend_from_slice(&0u16.to_be_bytes()); // NS
        p.extend_from_slice(&0u16.to_be_bytes()); // AR
        p.extend_from_slice(answers);
        p
    }

    #[test]
    fn query_asks_for_the_service_with_unicast_response() {
        let q = build_query();
        assert_eq!(&q[..12], &[0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
        // _espbuddy (9) _tcp (4) local (5) + zero, then PTR + 0x8001.
        assert_eq!(q[12], 9);
        assert_eq!(&q[13..22], b"_espbuddy");
        assert_eq!(q[22], 4);
        assert_eq!(&q[23..27], b"_tcp");
        assert_eq!(q[27], 5);
        assert_eq!(&q[28..33], b"local");
        assert_eq!(q[33], 0);
        assert_eq!(&q[34..38], &[0, 12, 0x80, 0x01]);
    }

    #[test]
    fn reads_names_with_compression_and_rejects_loops() {
        let mut buf = Vec::new();
        encode_name(&mut buf, "espbuddy-3f2a9c._espbuddy._tcp.local");
        let first_len = buf.len();
        // Un segundo nombre que apunta al primero.
        buf.push(3);
        buf.extend_from_slice(b"abc");
        buf.push(0xC0);
        buf.push(0);
        let (name, next) = read_name(&buf, first_len).unwrap();
        assert_eq!(name, "abc.espbuddy-3f2a9c._espbuddy._tcp.local");
        assert_eq!(next, buf.len());

        // Un puntero que se apunta a sí mismo se corta por el tope de saltos.
        let looped = [0xC0u8, 0x00];
        assert!(read_name(&looped, 0).is_none());
        assert!(read_name(&[0xC0u8], 0).is_none());
        assert!(read_name(&[5u8, b'a'], 0).is_none());
    }

    #[test]
    fn assembles_a_buddy_from_ptr_srv_txt_and_a() {
        let instance = "espbuddy-3f2a9c._espbuddy._tcp.local";
        let target = "espbuddy-3f2a9c.local";
        let mut answers = Vec::new();
        // PTR: owner es el servicio, rdata la instancia.
        let mut ptr = Vec::new();
        encode_name(&mut ptr, instance);
        rr(&mut answers, SERVICE, 12, &ptr);
        // SRV: prioridad 0, peso 0, puerto 80, target.
        let mut srv = Vec::new();
        srv.extend_from_slice(&0u16.to_be_bytes());
        srv.extend_from_slice(&0u16.to_be_bytes());
        srv.extend_from_slice(&80u16.to_be_bytes());
        encode_name(&mut srv, target);
        rr(&mut answers, instance, 33, &srv);
        // TXT: name=... y mac=...
        let mut txt = Vec::new();
        let name = "name=ESP32-GADGET-3F2A9C";
        txt.push(name.len() as u8);
        txt.extend_from_slice(name.as_bytes());
        let mac = "mac=3F:2A:9C";
        txt.push(mac.len() as u8);
        txt.extend_from_slice(mac.as_bytes());
        rr(&mut answers, instance, 16, &txt);
        // A: la IPv4 del target.
        rr(&mut answers, target, 1, &[192, 168, 0, 42]);
        let packet = response(&answers, 4);

        let mut acc = Accum::default();
        parse_packet(&packet, &mut acc);
        let found = assemble(&acc);
        assert_eq!(found.len(), 1);
        assert_eq!(found[0].name, "ESP32-GADGET-3F2A9C");
        assert_eq!(found[0].host, "192.168.0.42");
        assert_eq!(found[0].port, 80);
        assert_eq!(found[0].mac, "3F:2A:9C");
    }

    #[test]
    fn accumulates_records_split_across_packets_and_falls_back_without_txt() {
        let instance = "espbuddy-000001._espbuddy._tcp.local";
        let mut acc = Accum::default();
        let mut ptr = Vec::new();
        encode_name(&mut ptr, instance);
        let mut first = Vec::new();
        rr(&mut first, SERVICE, 12, &ptr);
        parse_packet(&response(&first, 1), &mut acc);

        let mut srv = Vec::new();
        srv.extend_from_slice(&0u16.to_be_bytes());
        srv.extend_from_slice(&0u16.to_be_bytes());
        srv.extend_from_slice(&8080u16.to_be_bytes());
        encode_name(&mut srv, "espbuddy-000001.local");
        let mut second = Vec::new();
        rr(&mut second, instance, 33, &srv);
        parse_packet(&response(&second, 1), &mut acc);
        // Aún sin A no hay nada que mostrar.
        assert!(assemble(&acc).is_empty());

        let mut third = Vec::new();
        rr(&mut third, "espbuddy-000001.local", 1, &[10, 0, 0, 7]);
        parse_packet(&response(&third, 1), &mut acc);
        let found = assemble(&acc);
        assert_eq!(found.len(), 1);
        assert_eq!(found[0].name, "espbuddy-000001");
        assert_eq!(found[0].host, "10.0.0.7");
        assert_eq!(found[0].port, 8080);
        assert_eq!(found[0].mac, "");
        assert!(found[0].name.ends_with("000001"));
    }

    #[test]
    fn ignores_foreign_services_and_other_record_types() {
        let mut acc = Accum::default();
        let mut answers = Vec::new();
        let mut ptr = Vec::new();
        encode_name(&mut ptr, "otro._http._tcp.local");
        rr(&mut answers, "_http._tcp.local", 12, &ptr);
        rr(&mut answers, "algo.local", 1, &[192, 168, 1, 2]);
        let packet = response(&answers, 2);
        parse_packet(&packet, &mut acc);
        assert!(assemble(&acc).is_empty());
    }

    #[test]
    fn malformed_packets_never_panic() {
        let valid = build_query();
        let mut acc = Accum::default();
        for cut in 0..valid.len() {
            parse_packet(&valid[..cut], &mut acc);
        }
        let truncated = [0u8, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0xC0, 0x00, 0, 1];
        parse_packet(&truncated, &mut acc);
        let huge = [0u8, 0, 0x84, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3];
        parse_packet(&huge, &mut acc);
        let mut deep = vec![0xC0u8, 0x0C];
        deep.resize(20, 0);
        parse_packet(&deep, &mut acc);
    }

    // ── S6: sondeo unicast por IPv4 alcanzable ──────────────────────────────

    fn route(dest: [u8; 4], prefix_len: u8) -> RoutePrefix {
        RoutePrefix {
            dest: Ipv4Addr::from(dest),
            prefix_len,
        }
    }

    fn status_body(ssid: &str, sta_ip: &str, mac: &str, connected: bool) -> String {
        format!(
            r#"{{"firmware":"esp32-gadget","sta":{{"connected":{connected},"ip":"{sta_ip}","mac":"{mac}"}},"ap":{{"ssid":"{ssid}"}}}}"#
        )
    }

    #[test]
    fn solo_genera_hosts_de_prefijos_privados_desde_24() {
        let routes = vec![
            route([192, 168, 100, 0], 24),
            route([192, 168, 100, 0], 24), // ruta duplicada (varias interfaces)
            route([192, 168, 2, 0], 24),
            route([172, 16, 5, 0], 24),
            route([192, 168, 0, 0], 30),
            // Se descartan: públicas, CGNAT y prefijos más anchos que /24.
            route([8, 8, 8, 0], 24),
            route([100, 64, 0, 0], 24),
            route([10, 0, 0, 0], 16),
            route([172, 15, 5, 0], 24),
            route([172, 32, 5, 0], 24),
            route([192, 168, 0, 0], 23),
        ];
        let self_ips = [Ipv4Addr::new(192, 168, 2, 50)];
        let hosts = candidate_hosts(&routes, &self_ips, 1024);

        assert_eq!(hosts.len(), 254 + 253 + 254 + 2, "{}", hosts.len());
        assert!(hosts.contains(&Ipv4Addr::new(192, 168, 100, 75)));
        assert!(hosts.contains(&Ipv4Addr::new(172, 16, 5, 1)));
        assert!(hosts.contains(&Ipv4Addr::new(172, 16, 5, 254)));
        assert!(hosts.contains(&Ipv4Addr::new(192, 168, 0, 1)));
        assert!(hosts.contains(&Ipv4Addr::new(192, 168, 0, 2)));
        // Red y broadcast fuera, y la IP propia excluida.
        assert!(!hosts.contains(&Ipv4Addr::new(192, 168, 100, 0)));
        assert!(!hosts.contains(&Ipv4Addr::new(192, 168, 100, 255)));
        assert!(!hosts.contains(&Ipv4Addr::new(192, 168, 2, 50)));
        assert!(!hosts.contains(&Ipv4Addr::new(192, 168, 2, 0)));
        assert!(!hosts.contains(&Ipv4Addr::new(192, 168, 2, 255)));
        assert!(!hosts.contains(&Ipv4Addr::new(8, 8, 8, 1)));
        assert!(!hosts.contains(&Ipv4Addr::new(100, 64, 0, 1)));
        assert!(!hosts.contains(&Ipv4Addr::new(10, 0, 0, 1)));
        assert!(!hosts.contains(&Ipv4Addr::new(172, 15, 5, 1)));
        assert!(!hosts.contains(&Ipv4Addr::new(172, 32, 5, 1)));
        let unique: std::collections::HashSet<_> = hosts.iter().collect();
        assert_eq!(unique.len(), hosts.len());
    }

    #[test]
    fn mascaras_31_y_32_no_tienen_red_ni_broadcast_y_respeta_el_tope_global() {
        let hosts31 = candidate_hosts(&[route([10, 0, 0, 0], 31)], &[], 1024);
        assert_eq!(hosts31, vec![Ipv4Addr::new(10, 0, 0, 0), Ipv4Addr::new(10, 0, 0, 1)]);
        let hosts32 = candidate_hosts(&[route([10, 0, 0, 7], 32)], &[], 1024);
        assert_eq!(hosts32, vec![Ipv4Addr::new(10, 0, 0, 7)]);

        let routes: Vec<RoutePrefix> = (1..=6)
            .map(|n| route([10, 0, n, 0], 24))
            .collect();
        let capped = candidate_hosts(&routes, &[], 1024);
        assert_eq!(capped.len(), 1024);
        let small = candidate_hosts(&routes, &[], 300);
        assert_eq!(small.len(), 300);
        let unique: std::collections::HashSet<_> = capped.iter().collect();
        assert_eq!(unique.len(), capped.len());
    }

    #[test]
    fn parsea_status_del_buddy_y_arma_nombre_mac_y_host() {
        let body = status_body("ESP Maxi", "192.168.100.75", "80:45:6B:35:DA:38", true);
        let buddy = parse_status_buddy(&body, "192.168.100.99", 80).expect("buddy");
        assert_eq!(buddy.name, "ESP Maxi");
        assert_eq!(buddy.host, "192.168.100.75");
        assert_eq!(buddy.port, 80);
        assert_eq!(buddy.mac, "35:DA:38");

        // Sin SSID cae al nombre derivado de los últimos tres bytes del MAC y
        // sin sta.ip usa la IPv4 sondeada; el puerto es el que se probó.
        let body = status_body("", "", "80:45:6B:35:DA:38", true);
        let buddy = parse_status_buddy(&body, "10.0.0.7", 8080).expect("buddy");
        assert_eq!(buddy.name, "ESP32-GADGET-35DA38");
        assert_eq!(buddy.host, "10.0.0.7");
        assert_eq!(buddy.port, 8080);
        assert_eq!(buddy.mac, "35:DA:38");
    }

    #[test]
    fn rechaza_status_ajenos_desconectados_o_rotos() {
        assert!(parse_status_buddy(
            &status_body("ESP Maxi", "192.168.100.75", "80:45:6B:35:DA:38", false),
            "192.168.100.75",
            80
        )
        .is_none());
        assert!(parse_status_buddy(
            r#"{"firmware":"otro","sta":{"connected":true}}"#,
            "192.168.100.75",
            80
        )
        .is_none());
        assert!(parse_status_buddy("no soy json", "192.168.100.75", 80).is_none());
        // `sta.connected` ausente no es `false`: se acepta el equipo.
        let body = r#"{"firmware":"esp32-gadget","sta":{"ip":"10.1.2.3","mac":"aa:bb:cc:dd:ee:ff"},"ap":{"ssid":""}}"#;
        let buddy = parse_status_buddy(body, "10.1.2.4", 80).expect("buddy");
        assert_eq!(buddy.name, "ESP32-GADGET-DDEEFF");
        assert_eq!(buddy.mac, "DD:EE:FF");
    }

    #[test]
    fn probe_http_contra_servidor_local() {
        use std::io::{Read, Write};
        use std::net::TcpListener;

        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).expect("listener");
        let port = listener.local_addr().unwrap().port();
        let server = std::thread::spawn(move || {
            let (mut stream, _) = listener.accept().expect("accept");
            let mut req = [0u8; 512];
            let n = stream.read(&mut req).expect("read request");
            let req = String::from_utf8_lossy(&req[..n]).to_string();
            assert!(req.starts_with("GET /api/status HTTP/1.1"), "{req}");
            let body = status_body("ESP Maxi", "192.168.100.75", "80:45:6B:35:DA:38", true);
            let resp = format!(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                body.len(),
                body
            );
            stream.write_all(resp.as_bytes()).expect("write");
        });

        let buddy = probe_host(
            "127.0.0.1",
            port,
            Duration::from_millis(500),
            Duration::from_millis(500),
        )
        .expect("buddy");
        server.join().expect("server");
        assert_eq!(buddy.name, "ESP Maxi");
        assert_eq!(buddy.host, "192.168.100.75");
        assert_eq!(buddy.port, port);
        assert_eq!(buddy.mac, "35:DA:38");
    }

    #[test]
    fn une_fuentes_sin_duplicados_y_ordena_por_nombre_y_host() {
        let buddy = |name: &str, host: &str, port: u16| DiscoveredBuddy {
            name: name.to_string(),
            host: host.to_string(),
            port,
            mac: String::new(),
        };
        let saved = buddy("Zeta", "10.0.0.5", 8080);
        let mdns = vec![
            buddy("Alfa", "10.0.0.1", 80),
            buddy("Duplicado", "10.0.0.5", 8080),
        ];
        let scan = vec![
            buddy("Alfa", "10.0.0.1", 80),
            buddy("Alfa", "10.0.0.2", 80),
        ];
        let merged = merge_buddies(Some(saved), mdns, scan);
        let pairs: Vec<(&str, &str, u16)> = merged
            .iter()
            .map(|b| (b.name.as_str(), b.host.as_str(), b.port))
            .collect();
        assert_eq!(
            pairs,
            vec![
                ("Alfa", "10.0.0.1", 80),
                ("Alfa", "10.0.0.2", 80),
                ("Zeta", "10.0.0.5", 8080),
            ]
        );
        assert!(merge_buddies(None, Vec::new(), Vec::new()).is_empty());
    }
}
