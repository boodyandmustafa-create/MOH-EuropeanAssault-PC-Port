"""Build the USA front-end menu from the user's original EA BIG archive."""
from pathlib import Path
import hashlib
import struct
import sys

def words(*values):
    return struct.pack("<%dI" % len(values), *values)

def read(buf, offset):
    return struct.unpack_from("<I", buf, offset)[0]

def put(buf, offset, *values):
    struct.pack_into("<%dI" % len(values), buf, offset, *values)

def add(buf, data, alignment=4):
    buf.extend(bytes(-len(buf) % alignment))
    offset = len(buf)
    buf.extend(data)
    return offset

def files(big):
    pos = 16
    for _ in range(int.from_bytes(big[8:12], "big")):
        start, size = struct.unpack_from(">II", big, pos)
        end = big.index(0, pos+8)
        yield big[pos+8:end].decode(), pos, big[start:start+size]
        pos = end+1

def menu(apt, const):
    # APT v6. File-relative offsets are fixed up by the player at load time.
    a = bytearray(apt)
    count = read(const,24)
    constants = [struct.unpack_from("<II",const,32+8*i) for i in range(count)]
    strings = bytearray(const[32+8*count:])
    def text(value):
        return 1, 32+8*count+add(strings,value.encode()+b'\0')
    def new(entry):
        constants.append(entry)
        return len(constants)-1
    def string(value):
        return add(a,value.encode()+b'\0')

    # Copy the original Multiplayer clip, including its on-load parameter
    # assignments. Each copy needs its own action, pool and event record.
    def button(name, up, down, depth, label=None, callback=None):
        pool = list(range(0x9c0,0x9ca))
        for i,value in [(1,label or name),(3,up),(4,down),(7,'_level0.mcFG.'+(callback or name)+'LAN')]:
            pool[i] = new(text(value))
        action = bytearray(a[0x236a8:0x23748])
        put(action,8,add(a,words(*pool)))
        for i in range(12,len(action)-3,4):
            v = read(action,i)
            if 0x24ae0 <= v < 0x24b30:
                put(action,i,add(a,a[v:v+4*read(action,i-4)]))
        event = add(a,words(512,0,add(a,action)))
        clip = bytearray(a[0x9db8:0x9df8])
        put(clip,8,depth)
        put(clip,52,string(name),0xffffffff,add(a,words(1,event)))
        return add(a,clip)

    online = button('Online','btnMultiplayer','ServiceRecord',41)
    constants[0x9c4] = text('Online')
    constants[0x9a5] = text('Online')
    for row,offset in enumerate([0x9df8,0x9db8,online,0x9d78,0x9d38,0x9cf8]):
        struct.pack_into('<f',a,offset+36,204.0+33*row)
    for frame,extra in [(0x3124,online),(0x328c,add(a,words(4,41)))]:
        n,start = struct.unpack_from('<II',a,frame)
        put(a,frame,n+1,add(a,a[start:start+n*4]+words(extra)))

    code = bytearray(a[0x237e8:0x238ac])
    pool = list(range(0xa1f,0xa2c))+[new(text('Online'))]
    put(code,4,len(pool),add(a,words(*pool)))
    block = bytearray(code[0x78:0x90])
    put(block,8,add(a,words(0xa3a)))
    put(block,20,add(a,words(new((7,5)),new((8,13)))))
    code[0x90:0x90] = block
    put(a,0x21560,add(a,code))

    # Extend the title timeline. A lobby has an entry frame, native focus
    # controller, then two frames refreshing the readouts until selection.
    frames = bytearray(a[0x2cc4:0x2cc4+445*8])
    def frame(*records):
        frames.extend(words(len(records),add(a,words(*records))))
    def script(data):
        return add(a,words(1,add(a,data)))
    def place(depth,character,name,x,y,scale=1.0):
        clip = bytearray(a[0x9cb8:0x9cf8])
        put(clip,4,0x3e,depth,character)
        struct.pack_into('<6f',clip,16,scale,0,0,scale,x,y)
        put(clip,40,0xffffffff,0,0,string(name),0xffffffff,0)
        return add(a,clip)
    def update(branch,parent,back):
        # field.text = extern.LAN... through the same accessor as extern.sku
        code = bytearray()
        def op(opcode,*args):
            code.append(opcode)
            code.extend(bytes(-len(code)%4)+words(*args))
        def push(*items):
            op(0x96,len(items),add(a,words(*(new((8,i)) for i in items))))
        pool = ['text','extern']
        fields = ['Heading'] if branch else ['Heading','Address','Status','Help','Hints']
        for field in fields:
            pool += ['read'+field,'LAN'+field]
        pool += ['LANReady', 'MP_SplitScreen', 'LANEditing']
        if back:
            pool.append('LANReturn'+back[0])
        op(0x88,len(pool),add(a,words(*(new(text(v)) for v in pool))))
        for i in range(len(fields)):
            push(2+i*2)
            code.append(0x1c)
            push(0,1)
            code.append(0x1c)
            push(3+i*2)
            code.extend([0x4e,0x4f])
        if back:
            push(1)
            code.append(0x1c)
            push(len(pool)-1)
            code.extend([0x4e,0x12])
            op(0x9d,9)
            code.extend(words(0x81,back[1])+bytes([6]))
        if branch: return code
        if parent is not None:
            # Keyboard save/cancel and controller buttons both leave this
            # page through the same check. Invalid edits stay on the field.
            push(1)
            code.append(0x1c)
            push(4+2*len(fields))
            code.append(0x4e)
            op(0x9d,9)
            code.extend(words(0x81,parent)+bytes([6]))
            return code
        # Start Multiplayer once, using the current profile and title instance.
        push(1)
        code.append(0x1c)
        push(2+2*len(fields))
        code.extend([0x4e,0x12])
        op(0x9d,14)
        op(0x96,2,add(a,words(0xa45,new((8,3+2*len(fields))))))
        code.extend([0x3d,0x17])
        return code

    def clear_footer():
        # _level0.mcHelp.killIcons() removes the previous prompt layout.
        def push(*args, after_op=False):
            return bytes([0x96]) + bytes(2 if after_op else 3) + words(len(args),add(a,words(*args)))
        return script(words(0x88,3,add(a,words(0xa00,0xa01,0xa61))) +
                      push(new((7,0)),new((8,0))) + bytes([0x1c]) +
                      push(new((8,1)),after_op=True) + bytes([0x4e]) +
                      push(new((8,2)),after_op=True) + bytes([0x52,0x17,0]))

    def select_back_footer():
        # Copy only the title movie's two-icon mcHelp.displayIcons call.
        # Stop before it registers the campaign back handler. Each page
        # needs private operands because APT fixes pointers up in place.
        code = bytearray(a[0x1dbcc:0x1dc2e])
        code[12:14] = bytes([0x96,0])  # omit stop() so page updates run
        for off in range(8, len(code), 12):
            ptr = read(code, off)
            size = 4 * read(code, off-4)
            put(code, off, add(a, a[ptr:ptr+size]))
        return script(code + bytes([0]))

    # Returning to the title restores its single Select prompt.
    n,start = struct.unpack_from('<II',frames,139*8)
    put(frames,139*8,n+1,add(a,a[start:start+4*n]+words(clear_footer())))

    def focus(names):
        # Clone the title's active__mainmenu controller with the visible controls.
        clip = bytearray(a[0xa550:0xa590])
        events = bytearray(a[0x21558:0x2157c])
        code = bytearray(a[0x237e8:0x23800+24*len(names)]+a[0x23878:0x238ac])
        pool = list(range(0xa1f,0xa2c))
        pool[1:1+len(names)] = [new(text(name)) for name in names]
        put(code,8,add(a,words(*pool)))
        for off in range(12,len(code)-3,4):
            ptr = read(code,off)
            if 0x24bdc<=ptr<0x24c40:
                put(code,off,add(a,a[ptr:ptr+4*read(code,off-4)]))
        put(events,8,add(a,code))
        for off,first,last in [(20,0x238ac,0x238c8),(32,0x238c8,0x23908)]:
            event = bytearray(a[first:last])
            for j in range(8,len(event)-3,4):
                ptr = read(event,j)
                if 0x24c40<=ptr<0x24c8c:
                    put(event,j,add(a,a[ptr:ptr+4*read(event,j-4)]))
            put(events,off,add(a,event))
        put(clip,52,string('lanControl'),0xffffffff,add(a,words(3,add(a,events))))
        return add(a,clip)

    # Each page has its own timeline and explicit parent. Back never opens a socket.
    parents = {'Online':'Back','Local':'Online','Dedicated':'Online'}
    pages = {
        'Online': [('LAN','Local'),('Dedicated','Dedicated')],
        'Local': [('Host','Host'),('Join','Join')],
        'Dedicated': [('Host','ServerHost'),('Join','ServerJoin')],
    }
    for role in ('Host','Join','ServerHost','ServerJoin'):
        pages[role] = [('Start Server' if role=='ServerHost' else 'Host Game' if role=='Host' else 'Join Game',
                        'Start'+role),('Settings','Edit'+role)]
        parents[role] = 'Dedicated' if role.startswith('Server') else 'Local'
    for role in ('Host','Join','ServerHost','ServerJoin'):
        pages['Edit'+role] = [('Next Field','Next'+role),('Save','Save'+role)]
    callbacks = []
    targets = {}
    for page,items in pages.items():
        first = len(frames)//8
        targets[page]=first
        callbacks.append((page,first))
        branch = page in ('Online','Local','Dedicated')
        parent=targets[page[4:]] if page.startswith('Edit') else None
        if parent is not None:
            callbacks.extend((action,first) for _,action in items)
        elif not branch:
            callbacks.append(('Start'+page,first))
        # Back is a mapped action, never a third focusable row.
        back = None
        if parent is None:
            dest = parents[page]
            back = (dest,139 if dest=='Back' else targets[dest])
        names = ['lanStart','lanSecond']
        controls = []
        for i,(label,action) in enumerate(items):
            clip = button(names[i],names[i-1],names[(i+1)%len(items)],45-i,label,action)
            struct.pack_into('<f',a,clip+36,(228+46*i) if branch else (300+34*i))
            controls.append(clip)
        fields = [('Heading',156)] if branch else [('Heading',156),('Address',185),('Status',210),('Help',235),('Hints',260)]
        labels = [place(25+i,205,'read'+key,215,y) for i,(key,y) in enumerate(fields)]
        # Reuse the dimmer and rules from the game's main menu header.
        def decoration(offset,depth,dy):
            rec = bytearray(a[offset:offset+64])
            put(rec,8,depth)
            struct.pack_into('<ff',rec,32,427.0,210.55+dy)
            return add(a,rec)
        backdrop = bytearray(a[0x8bc0:0x8c00])
        put(backdrop,52,string('lanMap'))
        logo = bytearray(a[0x8c80:0x8cc0])
        put(logo,4,0x3e)
        put(logo,40,0x59ffffff)
        put(logo,52,string('lanLogo'))
        frame(add(a,backdrop),add(a,logo),add(a,a[0x8c00:0x8c40]),decoration(0x19ed8,22,38.75),decoration(0x19f18,23,-31.5),
              decoration(0x19f18,24,197.5),clear_footer())
        frame(*controls,*labels,select_back_footer())
        # The refresh jump revisits the focus frame. Keep displayIcons
        # strictly before it: each invocation allocates more helpbar clips.
        refresh = len(frames)//8
        frame(focus(names))
        frame(script(update(branch,parent,back)+bytes([0])))
        frame(script(words(0x81,refresh)+bytes([6,0])))
        frame(*(add(a,words(4,depth)) for depth in (1,8,22,23,24,25,26,27,28,29,43,44,45,48,57)))
    put(a,0x91c,len(frames)//8,add(a,frames))

    pool = list(range(210))+[new(text(name+'LAN')) for name,_ in callbacks]
    init = bytearray(words(0x88,len(pool),add(a,words(*pool))))
    for index,(name,target) in enumerate(callbacks):
        init += bytes([0x96])
        init += bytes(-len(init)%4)+words(1,add(a,words(new((8,210+index)))))
        body = words(0x83,string('FSCommand:LAN'+name),string(''))
        if target is not None:
            body += words(0x81,target)+bytes([6])
        init += words(0x9b,string(''),0,string(''),len(body),0x98765432,0x12345678)
        init += body+bytes([0x1d])
    init += bytes([0x96]) + bytes(-(len(init)+1)%4) + a[0x19fb0:0x1cbcc]
    put(a,0x8ba4,add(a,init))


    header = bytearray(const[:32])
    put(header,24,len(constants))
    shift = 8*(len(constants)-count)
    table = b''.join(words(k,v+shift if k==1 else v) for k,v in constants)
    return a,header+table+strings

def connected_menu(apt, const):
    # Invoke the game's Multiplayer action once when the synchronized
    # profile reaches active__mainmenu. Back still leads to the normal menu.
    a = bytearray(apt)
    c = bytearray(const)
    # Use the original pool entries for extern and MP_SplitScreen. The
    # unused trace message at index 0x9fc provides a spare string slot.
    pos = read(c,32+8*0x9fc+4)
    assert c[pos:pos+3]==b'@@@'
    c[pos:pos+10]=b'LANResume\0'
    pool = [14,0x9fc,31]
    # Use the existing pool-reference constants and numeric zero.
    def ref(n):
        return next(i for i in range(read(c,24)) if c[32+i*8:40+i*8]==words(8,n))
    def push(*indexes):
        return words(0x96,len(indexes),add(a,words(*indexes)))
    code = words(0x88,3,add(a,words(*pool)))
    code += push(ref(0))+bytes([0x1c,0x96,0,0])+words(1,add(a,words(ref(1))))
    # Skip the call for a false (zero) return on subsequent visits.
    code += bytes([0x4e,0x12,0x9d,0])+words(14)
    code += push(0xa45,ref(2))+bytes([0x3d,0x17,0])
    action = add(a,words(1,add(a,code)))
    put(a,0x3174,5,add(a,a[0x7624:0x7634]+words(action)))
    # The frontend can reuse this archive after a lobby disconnect. Add
    # Online to the same timeline after installing the one-shot resume
    # action, so returning to the title still permits a new connection.
    return menu(a,c)




def lobby_status(a, const, root, seat):
    """An APT sprite polls extern values even when the lobby timeline stops."""
    chars = read(a,root+24)
    n = read(a,root+20)
    count=read(const,24)
    pool=[struct.unpack_from('<II',const,32+i*8) for i in range(count)]
    strings=bytearray(const[32+count*8:])
    def constant(k,v):
        pool.append((k,v))
        return len(pool)-1
    def text(s):
        return constant(1,32+count*8+add(strings,s.encode()+b'\0'))
    def place(depth,kind,x,y,name):
        return add(a,words(3,0x36,depth,kind)+struct.pack('<6f',1,0,0,1,x,y)+
                   words(0xffffffff,0,0,add(a,name.encode()+b'\0'),0xffffffff,0))
    label=read(a,chars+4*49)
    status=bytearray(a[label:label+60])
    struct.pack_into('<4f',status,8,-300,-2,300,26)
    put(status,28,2,0xffcccccc)
    struct.pack_into('<f',status,36,15)
    put(status,52,add(a,b'Connected\0'),add(a,bytes(4)))
    field=add(a,status)
    labels=['text','extern','peerLine','LANPeer']
    def update():
        code=bytearray(words(0x88,len(labels),add(a,words(*(text(k) for k in labels)))))
        def push(*indices):
            code.append(0x96)
            code.extend(bytes(-len(code)%4)+words(len(indices),add(a,words(*(constant(8,i) for i in indices)))))
        push(2)
        code.append(0x1c)
        push(0,1)
        code.append(0x1c)
        push(3)
        code.extend([0x4e,0x4f,0])
        return add(a,words(1,add(a,code)))
    sprite_frames=words(1,add(a,words(place(1,n,0,0,'peerLine'))))
    sprite_frames+=words(1,add(a,words(update())))
    sprite_frames+=words(1,add(a,words(add(a,words(1,add(a,words(0x81,1)+bytes([6,0])))))))
    sprite=add(a,words(5,0x09876543,3,add(a,sprite_frames),0))
    put(a,root+20,n+2,add(a,a[chars:chars+4*n]+words(field,sprite)))
    frame=read(a,root+12)+9*8
    num,ptr=struct.unpack_from('<II',a,frame)
    put(a,frame,num+1,add(a,a[ptr:ptr+4*num]+words(place(150,n+1,427,87,'lanPeer'))))
    head=bytearray(const[:32])
    put(head,24,len(pool))
    shift=8*(len(pool)-count)
    return head+b''.join(words(k,v+shift if k==1 else v) for k,v in pool)+strings

def quit_screen(apt, const, restart=False):
    """Ask the game to unload the map through its normal pause command."""
    a=bytearray(apt)
    frame=read(a,read(const,20)+12)
    count,entries=struct.unpack_from('<II',a,frame)
    command=a.index(b'FSCommand:levelRestartLevel\0' if restart else b'FSCommand:levelQuitLevel\0')
    action=add(a,words(1,add(a,words(0x83,command,add(a,bytes(4)),0))))
    put(a,frame,count+1,add(a,a[entries:entries+4*count]+words(action)))
    return a,const

def private_screen(apt, const, screen, seat):
    # Preserve both player objects and their callbacks. Only display transforms
    # differ between peers, so the game still processes the same lobby state.
    a = bytearray(apt)
    root = read(const,20)
    frames = read(a,root+12)
    chars = read(a,root+24)
    waiting = screen.startswith('mp_creategame')
    setup = screen == 'mp_4photseat'
    waiting |= setup
    if waiting:
        # Don't publish host key prompts to the shared help bar.
        const = const.replace(b'mcHelp\0', b'noHelp\0')
    for frame in range(read(a,root+8)):
        count,records = struct.unpack_from('<II',a,frames+8*frame)
        for j in range(count):
            p = read(a,records+j*4)
            if read(a,p)!=3 or not read(a,p+4)&2:
                continue
            ptr = read(a,p+52)
            name = a[ptr:a.index(0,ptr)].decode() if ptr else ''
            sx,b,c,sy,x,y = struct.unpack_from('<6f',a,p+16)
            if waiting:
                if frame==0 and 430<x<470 and y<60:
                    label = read(a,chars+4*read(a,p+12))
                    assert read(a,label)==2
                    put(a,label+52,add(a,b'Game Lobby\0' if setup else b'Waiting for Host\0'))
                    # Reuse the screen's own typeface and animation for status.
                    message = b'Connecting players...' if setup else b'Host is choosing the game mode'
                    if 'options' in screen:
                        message = b'Host is setting match rules'
                    elif screen.endswith(('deathmatch','custom')):
                        message = b'Host is choosing the map'
                    elif screen.endswith('objective'):
                        message = b'Host is choosing an objective'
                    status = bytearray(a[label:label+60])
                    put(status,52,add(a,message+b'\0'),add(a,bytes(4)))
                    struct.pack_into('<4f',status,8,-300,-2,300,30)
                    put(status,28,2)
                    n = read(a,root+20)
                    table = a[chars:chars+n*4]+words(add(a,status))
                    put(a,root+20,n+1,add(a,table))
                    y_status = 425 if b'imgMap\0' in a else 220
                    item = words(3,14,160,n)+struct.pack('<6f',1,0,0,1,427,y_status)
                    item += words(0xffffffff,0,0,0,0xffffffff,0)
                    entries = a[records:records+count*4]+words(add(a,item))
                    put(a,frames,count+1,add(a,entries))
                elif name!='imgMap' and not (frame==0 and not name and
                                             (round(x),round(y)) in ((286,55),(427,408))):
                    struct.pack_into('<f',a,p+32,-3000)
                continue
            if name.startswith(('ui_', 'spn', 'txtPlayer', 'mcActionBtn', 'mcBackBtn', 'mcMask')):
                if name.endswith(str(seat)):
                    scale = 1.6
                    if name.startswith(('mcActionBtn','mcBackBtn')):
                        x = 314 if name.startswith('mcAction') else 457
                        struct.pack_into('<6f',a,p+16,sx*1.25,b,c,sy*1.25,x,422)
                        continue
                    cx = (291 if setup else 290)+272*(seat%2)
                    cy = (173 if setup else 170)+179*(seat//2)
                    struct.pack_into('<6f',a,p+16,sx*scale,b*scale,c*scale,sy*scale,
                                     427+(x-cx)*scale,240+(y-cy)*scale)
                    continue
            elif name or x or y:
                continue
            # Hide the shared four-way dividers and unused player panels.
            struct.pack_into('<f',a,p+32,-3000)
    if screen=='mp_offlinemain_lobby':
        const=lobby_status(a,const,root,seat)
    return a,const

def replace_screen(outer, pos, archive, edit):
    parts = list(files(archive))
    apt,const = edit(parts[0][2],parts[1][2])
    if parts[0][0].lower() == 'title.apt':
        # Change only the button caption, preserving its focus ID and action.
        caption = read(const,32+8*0x9c1+4)
        old = b'$SP_Multiplayer\0'
        if const[caption:caption+len(old)] != old:
            raise ValueError("Unexpected local multiplayer caption")
        const = bytearray(const)
        const[caption:caption+len(old)] = b'Splitscreen'.ljust(len(old),b'\0')
    inner = bytearray(archive[:int.from_bytes(archive[16:20],'big')])
    for i,(_,entry,old) in enumerate(parts):
        data = apt if i==0 else const if i==1 else old
        struct.pack_into('>II',inner,entry,add(inner,data,128),len(data))
    put(inner,4,len(inner))
    struct.pack_into('>II',outer,pos,add(outer,inner,16),len(inner))

def build(source, target, seat=None):
    raw = source.read_bytes()
    if hashlib.sha256(raw).hexdigest() != '98b2a0afbec592c8efd3d1852cf9ff331152e832baa20fb8ebb6633af3a28fe0':
        raise ValueError("Expected the unmodified USA mohfe.viv")
    if source.resolve()==target.resolve():
        raise ValueError("Output must be separate from the game data")
    # The nested BIG uses little endian total length and 128-byte alignment.
    outer = bytearray(raw)
    for name,pos,archive in files(raw):
        screen = name.lower().removeprefix('scrns\\').removesuffix('.big')
        if screen=='title':
            replace_screen(outer,pos,archive,menu if seat is None else connected_menu)
        elif screen=='mp_pause' and seat==0:
            directory = target.with_suffix('')
            directory.mkdir(parents=True,exist_ok=True)
            for file,restart in [('leave.big',False),('rematch.big',True)]:
                tmp=bytearray(8)
                replace_screen(tmp,0,archive,lambda a,c: quit_screen(a,c,restart))
                start,size=struct.unpack_from('>II',tmp)
                (directory/file).write_bytes(tmp[start:start+size])
        elif seat is not None and (screen in ('mp_4photseat','mp_offlinemain_lobby')
                                   or (seat!=0 and screen.startswith('mp_creategame'))):
            replace_screen(outer,pos,archive,lambda a,c: private_screen(a,c,screen,seat))
            directory = target.with_suffix('')
            directory.mkdir(parents=True,exist_ok=True)
            start,size = struct.unpack_from('>II',outer,pos)
            (directory / (screen+'.big')).write_bytes(outer[start:start+size])
    struct.pack_into('>I',outer,4,len(outer))
    target.parent.mkdir(parents=True,exist_ok=True)
    target.write_bytes(outer)

if __name__ == '__main__':
    source,target = map(Path,sys.argv[1:])
    build(source,target)
    build(source,target.with_name('lan_host.viv'),0)
    build(source,target.with_name('lan_join.viv'),1)
    build(source,target.with_name('lan_third.viv'),2)
    build(source,target.with_name('lan_fourth.viv'),3)
