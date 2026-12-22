"""Read/write file service for MD1 (CCCI FS, ch 14 -> 15) on COPIES of the
calibration partitions under /root/modem/fs. Real partitions are never touched."""
import os, shutil, struct

ROOT = '/root/modem/fs'
DRIVES = {'Z': 'nvdata/md', 'X': 'protect1/md', 'Y': 'protect2/md',
          'W': 'md_sec', 'V': 'nvdata/md_cmn', 'S': 'nvcfg', 'T': 'tdrive'}
NOT_FOUND, BAD_HANDLE, PARAM = -9, -10, -2
i32 = lambda v: struct.pack('<i', v)
u32 = lambda b: struct.unpack('<I', b[:4])[0]

def path(raw):
    s = raw.decode('utf-16-le').split('\0')[0]
    if len(s) < 2 or s[1] != ':' or s[0].upper() not in DRIVES:
        raise ValueError(f'unmapped path {s!r}')
    cur = os.path.join(ROOT, DRIVES[s[0].upper()])
    for part in s[2:].split('\\'):
        if part in ('', '.', '..'):
            continue
        hit = os.path.join(cur, part)
        if not os.path.exists(hit) and os.path.isdir(cur):   # FAT-style case folding
            for n in os.listdir(cur):
                if n.lower() == part.lower():
                    hit = os.path.join(cur, n); break
        cur = hit
    return s, cur

class Fs:
    def __init__(self):
        self.h, self.next = {}, 1

    def open(self, p, flags):
        mode = os.O_RDONLY if flags & 0x100 else os.O_RDWR
        if flags & 0x20000: mode |= os.O_CREAT | os.O_TRUNC
        elif flags & 0x10000: mode |= os.O_CREAT
        try:
            fd = os.open(p, mode, 0o660)
        except OSError:
            return NOT_FOUND
        h, self.next = self.next, self.next + 1
        self.h[h] = fd
        return h

    def handle(self, op, a):
        try:
            return self.dispatch(op, a)
        except ValueError as e:
            print(f'  !! FS op {op:#x}: {e}')
            return None if op in (0x1022, 0x1024, 0x1026) else [i32(NOT_FOUND)]

    def dispatch(self, op, a):
        """returns reply parameter list, or None if the op is not implemented"""
        if op == 0x1001:
            s, p = path(a[0]); flags = u32(a[1]); r = self.open(p, flags)
            print(f'  FS open {s} flags={flags:#x} -> {r}')
            return [i32(r)]
        if op in (0x1002, 0x1003, 0x1004, 0x1005, 0x1009):
            fd = self.h.get(u32(a[0]))
            if fd is None:
                return [i32(BAD_HANDLE)]
            if op == 0x1002:
                off, wh = struct.unpack('<i', a[1][:4])[0], u32(a[2])
                return [i32(os.lseek(fd, off, wh))]
            if op == 0x1003:
                d = os.read(fd, u32(a[1]))
                print(f'  FS read h={u32(a[0])} want={u32(a[1])} got={len(d)}')
                return [i32(0), struct.pack('<I', len(d)), d]
            if op == 0x1004:
                n = os.write(fd, a[1][:u32(a[2])])
                print(f'  FS write h={u32(a[0])} {n} bytes')
                return [i32(0), struct.pack('<I', n)]
            if op == 0x1005:
                os.close(self.h.pop(u32(a[0])))
                return [i32(0)]
            return [i32(0), struct.pack('<I', os.fstat(fd).st_size)]
        if op in (0x1022, 0x1024, 0x1026):          # compound open/.../read|write/close
            return self.compound(op, a)
        if op == 0x1021:                    # restore from backup: nothing is restored
            s, p = path(a[0]); r = 0 if os.path.exists(p) else -19
            print(f'  FS restore {s} -> {r}'); return [i32(r)]
        if op in (0x100b, 0x100c):          # rename / move-copy
            (s, p), (d, q) = path(a[0]), path(a[1])
            flag = u32(a[2]) if op == 0x100c else 2
            try:
                shutil.move(p, q) if flag & 2 else shutil.copyfile(p, q)
                r = 0
            except OSError:
                r = NOT_FOUND
            print(f'  FS move {s} -> {d} flag={flag:#x} r={r}'); return [i32(r)]
        if op == 0x1025:                    # file timestamps: mtime, atime, ctime
            s, p = path(a[0])
            try:
                t = os.stat(p); r = [i32(0), struct.pack('<3Q', int(t.st_mtime), int(t.st_atime), int(t.st_ctime))]
            except OSError:
                r = [i32(NOT_FOUND), bytes(24)]
            print(f'  FS detail {s} -> {struct.unpack("<i", r[0])[0]}'); return r
        if op == 0x101a:                    # GetDrive(type, serial, altmask)
            t = u32(a[0]); r = ord('Z') if t == 4 else PARAM
            print(f'  FS getdrive type={t} -> {r}'); return [i32(r)]
        if op == 0x1012:                    # FindFirst: only "nothing matches" is needed
            s, p = path(a[0])
            print(f'  FS findfirst {s} -> {NOT_FOUND}')
            return [i32(NOT_FOUND), bytes(52), b'']
        if op == 0x101c:
            return [i32(0)]
        if op == 0x1006:
            for fd in self.h.values(): os.close(fd)
            self.h.clear(); return [i32(0)]
        if op == 0x1007:
            s, p = path(a[0]); print('  FS mkdir', s)
            if os.path.isdir(p): return [i32(0)]
            try: os.mkdir(p); return [i32(0)]
            except OSError: return [i32(NOT_FOUND)]
        if op == 0x1010:
            s, p = path(a[0])
            r = NOT_FOUND if not os.path.exists(p) else (0x10 if os.path.isdir(p) else 0x20)
            print(f'  FS attr {s} -> {r}'); return [i32(r)]
        if op == 0x100f:
            s, p = path(a[0]); print('  FS delete', s)
            try: os.remove(p); return [i32(0)]
            except OSError: return [i32(NOT_FOUND)]
        return None

    def compound(self, op, a):
        """0x1022 read, 0x1024 write, 0x1026 extended read; layouts from stock md_fsd"""
        try:
            s, p = path(a[0])
        except ValueError as e:             # fail the open, as stock would
            print(f'  FS cmpt {op:#x} {e}')
            out = [struct.pack('<Ii', 0, NOT_FOUND)]
            if op == 0x1024:
                return out + [i32(NOT_FOUND), struct.pack('<I', 0)]
            out += [struct.pack('<I', 0), struct.pack('<I', 0), b'']
            return out + [i32(NOT_FOUND)] if op == 0x1026 else out
        f = list(struct.unpack('<%di' % (len(a[1]) // 4), a[1]))
        opmap, flags = f[0], f[3] & 0xffffffff
        write, ex = op == 0x1024, op == 0x1026
        off, whence = (f[4], f[5]) if write else (f[5], f[6])
        length = f[7] if write else f[8]
        h = f[10] if ex else f[8] if write else -1    # handle of an already open file
        done, res, count, size, data = 0, 0, 0, 0, b''
        if opmap & 1:
            h = self.open(p, flags)
            if h < 0:
                res = h
            else:
                done = 1
        fd = self.h.get(h)
        try:
            if fd is not None:
                if not write and opmap & 2:
                    size = os.fstat(fd).st_size
                    if ex and opmap & 8 and length <= 0:
                        length = size
                if opmap & 4:
                    os.lseek(fd, off, whence)
                if write and opmap & 0x20:
                    count = os.write(fd, a[2][:length])
                if not write and opmap & 8:
                    data = os.read(fd, length); count = len(data)
                if opmap & 0x10:
                    os.close(self.h.pop(h))
                if not write:
                    done = opmap
        except OSError as e:
            print('  FS compound error', e); res = -3
        print(f'  FS cmpt {op:#x} {s} map={opmap:#x} flags={flags:#x} off={off}/{whence} '
              f'len={length} -> h={h} res={res} n={count} size={size}')
        out = [struct.pack('<Ii', done, res)]
        if write:
            return out + [i32(h), struct.pack('<I', count)]
        out += [struct.pack('<I', size), struct.pack('<I', count), data]
        return out + [i32(h)] if ex else out
