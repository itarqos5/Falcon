#!/usr/bin/env python3
"""Iris GLSL (as dumped by dump_iris) -> SPIR-V -> Shader Model 3.0 HLSL, checked with d3dcompiler_47.

    python3 translate.py <dump dir> <out dir> <fxc runner> [-j N]

A prototype of the translation the D3D9 renderer needs; "OK" means compiles, not "draws right".
"""
import argparse, collections, concurrent.futures as futures, pathlib, re, subprocess

# The #version line with the #extension/comment lines after it: declarations go right below.
HEADER = re.compile(r'(#version[^\n]*\n(?:[ \t]*(?://[^\n]*|#extension[^\n]*)?\n)*)')
MAIN = re.compile(r'\bvoid\s+main\s*\(\s*(?:void)?\s*\)')
FRAGDATA = 'layout(location = 0) out vec4 irisFragData[8];'


def declare(src, text):
    return HEADER.sub(lambda m: m.group(1) + text, src, count=1)


def wrap_main(src, before='', after=''):
    src, n = MAIN.subn('void falconMain()', src)
    return src + f'\nvoid main() {{ {before}falconMain(); {after}}}\n' if n else src


def strip_comments(src):
    return re.sub(r'//[^\n]*|/\*.*?\*/', ' ', src, flags=re.S)


def needs_frag_depth(src):
    return bool(re.search(r'\bgl_FragCoord\b(?!\s*\.\s*(?:xy|st|x|y)\b)', strip_comments(src)))


def closing(src, open_at):
    """The index of the bracket closing the one at open_at."""
    depth = 0
    for i in range(open_at, len(src)):
        depth += {'(': 1, ')': -1, '{': 1, '}': -1, '[': 1, ']': -1}.get(src[i], 0)
        if depth == 0:
            return i
    return len(src) - 1


def split_args(text):
    parts, depth, start = [], 0, 0
    for i, ch in enumerate(text):
        depth += {'(': 1, '[': 1, ')': -1, ']': -1}.get(ch, 0)
        if ch == ',' and depth == 0:
            parts.append(text[start:i])
            start = i + 1
    return parts + [text[start:]]


FUNCTION = re.compile(r'\b(?!(?:if|for|while|switch|else|return|do)\b)[A-Za-z_]\w*\s+(\w+)\s*\(([^()]*)\)\s*\{')


def pass_texel_sizes(src, uniforms, fetched):
    """A function that texelFetches a sampler parameter also takes that texture's texel size, from every caller."""
    params, functions = set(), {}
    forwarding = set()  # names of the functions that need a size, found until no new caller turns up
    while True:
        found = {name for name, args, body in
                 [(m.group(1), m.group(2), src[m.end() - 1:closing(src, m.end() - 1) + 1])
                  for m in FUNCTION.finditer(src)]
                 for p in [re.search(r'\bsampler[23]D\s+(\w+)', args)] if p
                 and re.search(rf'\b(?:{"|".join(["texelFetch", "textureSize", *forwarding])})\s*\(\s*{p.group(1)}\s*,', body)}
        if found <= forwarding:
            break
        forwarding |= found
    for m in reversed(list(FUNCTION.finditer(src))):
        body = src[m.end() - 1:closing(src, m.end() - 1) + 1]
        needed = {}
        for i, arg in enumerate(split_args(m.group(2))):
            p = re.search(r'\bsampler([23])D\s+(\w+)\s*$', arg)
            if p and re.search(rf'\b(?:{"|".join(["texelFetch", "textureSize", *map(re.escape, forwarding)])})\s*\(\s*{p.group(2)}\s*,', body):
                needed[i] = (p.group(1), p.group(2))
        if needed:
            args = split_args(m.group(2))
            for i, (d, name) in needed.items():
                args[i] += f', vec{d} falconTexel_{name}'
                params.add(name)
            src = src[:m.start(2)] + ','.join(args) + src[m.end(2):]
            functions[m.group(1)] = needed
    for function, needed in functions.items():
        for m in reversed(list(re.finditer(rf'\b{function}\s*\(', src))):
            end = closing(src, m.end() - 1)
            args = split_args(src[m.end():end])
            if 'sampler' in args[0] or 'falconTexel_' in src[m.end():end]:
                continue  # the definition itself
            for i in needed:
                if i < len(args):
                    name = args[i].strip()
                    args[i] += f', falconTexel_{name}'
                    if name in uniforms:
                        fetched.add(name)
            src = src[:m.end()] + ','.join(args) + src[end:]
    return src, params


def explicit_lod(src):
    """Implicit-derivative texture lookups -> the explicit level-0 forms. SM3 has no derivatives in ps_3_0
    and fxc spends a long time proving it; tex2Dlod (what textureLod becomes) compiles about ten times faster."""
    blank = re.sub(r'//[^\n]*|/\*(?:.|\n)*?\*/|^[ \t]*#[^\n]*',
                   lambda m: re.sub(r'[^\n]', ' ', m.group(0)), src, flags=re.M)
    renames = {'texture': 'textureLod', 'textureProj': 'textureProjLod',
               'textureOffset': 'textureLodOffset', 'textureProjOffset': 'textureProjLodOffset'}
    calls = []
    for m in re.finditer(r'(?<![.\w])(textureProjOffset|textureProj|textureOffset|texture)\s*\(', blank):
        calls.append(m)
    for m in reversed(calls):
        name = m.group(1)
        open_at = m.end() - 1
        end = closing(blank, open_at)
        args = [a.strip() for a in split_args(src[open_at + 1:end])]
        # texture(s, P[, bias]) / textureProj(s, P[, bias]) lose the bias: there is no derivative to bias now
        if name in ('texture', 'textureProj'):
            if len(args) not in (2, 3):
                continue
            new = f'{renames[name]}({args[0]}, {args[1]}, 0.0)'
        else:
            if len(args) != 3:
                continue
            new = f'{renames[name]}({args[0]}, {args[1]}, 0.0, {args[2]})'
        src = src[:m.start()] + new + src[end + 1:]
    return src


def compare_shadows(src, notes):
    """sampler2DShadow: INTZ has no hardware comparison, so the shader compares (GL_LEQUAL, one point sample)."""
    if not re.search(r'\bsampler2DShadow\b', src):
        return src
    helpers = {'texture': 'falconShadow', 'textureLod': 'falconShadow', 'textureProj': 'falconShadowProj'}

    def rewrite(text, name):
        def call(m):
            end = closing(text, m.start(2))
            args = split_args(text[m.start(2) + 1:end])
            return f'{helpers[m.group(1)]}({name}, {args[1].strip()}'
        # from the last call to the first, so earlier positions stay valid
        for m in reversed(list(re.finditer(rf'\b(textureLod|textureProj|texture)\s*(\()\s*{name}\s*,', text))):
            end = closing(text, m.start(2))
            text = text[:m.start()] + call(m) + text[end:]
        return text

    # Falcon's shim also has shadow2D for plain samplers (undefined in GL): it would clash once the types are one
    src = re.sub(r'^vec4 irisShadow2D(?:Proj)?\(sampler2D s, [^\n]*\n', '', src, flags=re.M)
    # parameters first: their names only mean a shadow sampler inside their own function
    for m in reversed(list(re.finditer(r'\b(?:void|[iu]?vec[234]|float|int)\s+\w+\s*\(([^()]*\bsampler2DShadow\b[^()]*)\)\s*\{', src))):
        end = closing(src, m.end() - 1)
        body = src[m.end() - 1:end + 1]
        for name in re.findall(r'\bsampler2DShadow\s+(\w+)', m.group(1)):
            body = rewrite(body, name)
        src = src[:m.end() - 1] + body + src[end + 1:]
    for name in re.findall(r'\buniform\s+(?:(?:lowp|mediump|highp)\s+)?sampler2DShadow\s+(\w+)', src):
        src = rewrite(src, name)
    if re.search(r'\b(?:textureGrad|textureOffset|textureGather)\w*\s*\(\s*shadow', src):
        notes.append('a shadow lookup other than texture/textureLod/textureProj was not rewritten')
    src = re.sub(r'\bsampler2DShadow\b', 'sampler2D', src)
    return declare(src, 'float falconShadow(sampler2D s, vec3 c) { return step(c.z, textureLod(s, c.xy, 0.0).r); }\n'
                        'float falconShadowProj(sampler2D s, vec4 c) { return falconShadow(s, c.xyz / c.w); }\n')


BUILTINS = set('float int uint bool vec2 vec3 vec4 ivec2 ivec3 ivec4 uvec2 uvec3 uvec4 bvec2 bvec3 bvec4 mat2 mat3 mat4 mat2x3 mat3x2 mat2x4 mat4x2 mat3x4 mat4x3 '
               'true false sin cos tan asin acos atan sinh cosh tanh asinh acosh atanh pow exp log exp2 log2 sqrt inversesqrt '
               'abs sign floor ceil trunc round roundEven fract mod modf min max clamp mix step smoothstep length distance dot cross normalize faceforward reflect refract transpose inverse '
               'greaterThan lessThan greaterThanEqual lessThanEqual equal notEqual any all isnan isinf radians degrees '
               'texelFetch texelFetch2D texelFetch3D texture texture2D texture3D textureCube textureLod texture2DLod texture3DLod textureCubeLod '
               'textureProj textureProjLod textureSize textureQueryLevels bitfieldExtract bitfieldInsert'.split())


def declared_uniforms(code):
    return {name.strip(): kind for kind, names in re.findall(r'\buniform\s+(\w+)\s+([\w\s,]+);', code) for name in names.split(',')}


def hoist_constants(vert, frag):
    """Varyings that only depend on uniforms (sun direction and the like) are worked out again by the pixel shader:
    ps_3_0 has only ten registers for what really changes across a triangle."""
    code = strip_comments(vert)
    main = MAIN.search(code)
    if not main:
        return frag
    start = code.index('{', main.end())
    body = code[start + 1:closing(code, start)]
    uniforms = declared_uniforms(code)  # "uniform mat4 a, b;" declares both
    pixel_uniforms = declared_uniforms(strip_comments(frag))
    consts = {m.group(1): m.group(0).strip() for m in re.finditer(r'^[ \t]*const\s+\w+\s+(\w+)\s*=[^;{]*;', code, re.M)
              if code[:m.start()].count('{') == code[:m.start()].count('}')}  # global ones only

    def constant(word):
        """The declaration of a global const, after those it is made of."""
        lines = []
        for other in re.findall(r'(?<![.\w])[A-Za-z_]\w*', consts[word].split('=', 1)[1]):
            if other in consts and other != word:
                lines += constant(other)
        return lines + [('const', word)]

    functions = {}
    for m in FUNCTION.finditer(code):
        if m.group(1) != 'main':
            text = code[m.start():closing(code, m.end() - 1) + 1]
            functions.setdefault(m.group(1), []).append(text)

    def pure(word, seen):
        """The declarations a function needs, itself last; None if it reads anything that varies per vertex."""
        lines = []
        for text in functions[word]:
            local = set(re.findall(r'\b(?:float|int|bool|vec[234]|mat[34])\s+(\w+)', text))
            if re.search(r'\b(?:out|inout)\b', text):
                return None
            for other in re.findall(r'(?<![.\w])[A-Za-z_]\w*', text):
                if other in BUILTINS or other in local or other == word or other in ('return', 'if', 'else', 'for', 'const', 'in'):
                    continue
                if other in uniforms:
                    lines.append(('uniform', other))
                elif other in consts:
                    lines += constant(other)
                elif other in functions and other not in seen:
                    inner = pure(other, seen | {word})
                    if inner is None:
                        return None
                    lines += inner
                else:
                    return None
        return lines + [('function', word)]

    def resolve(name, seen):
        """What to repeat for a value that is the same at every vertex (every assignment to it, in order), or None."""
        found = list(re.finditer(rf'(?<![.\w]){name}\s*(?:\.\w+\s*)?(?:[-+*/]?=(?!=)|\+\+|--)', body))
        if not found:
            return None
        lines, own = [], []
        for n, at in enumerate(found):
            before = body[:at.start()]
            if before.count('{') != before.count('}') or re.search(r'\b(?:if|else|for|while)\s*\([^;{}]*\)\s*(?:\w+\s+)?$', before):
                return None
            statement = body[at.start():body.index(';', at.start())]
            operator = re.match(rf'{name}\s*(?:\.\w+\s*)?([-+*/]?=)', statement)
            if not operator or (n == 0 and not re.match(rf'{name}\s*=', statement)):
                return None
            expression = statement[operator.end():]
            for word in re.findall(r'(?<![.\w])[A-Za-z_]\w*', expression):
                if word in BUILTINS or word == name or word in seen:
                    continue
                if word in uniforms:
                    lines.append(('uniform', word))
                elif word in functions:
                    needed = pure(word, {word})
                    if needed is None:
                        return None
                    lines += needed
                elif word in consts:
                    lines += constant(word)
                else:
                    declared = re.search(rf'\b(float|vec[234]|int|mat[34])\s+{word}\s*=', body)
                    # another varying already worked out from uniforms (a cloud colour made from the other one)
                    shared = not declared and re.search(rf'\b(?:out|varying)\s+(?:float|vec[234]|int|mat[34])\s+{word}\s*;', code) \
                        and re.search(rf'\b(?:in|varying)\s+(?:float|vec[234]|mat[34])\s+{word}\s*;', frag)
                    inner = resolve(word, seen | {name}) if declared or shared else None
                    if inner is None:
                        return None
                    lines += inner if shared else inner + [('local', f'{declared.group(1)} {word}')]
                seen.add(word)
            own.append(('value', ' '.join(statement.split()) + ';'))
        return lines + own

    # one name per declaration ("varying vec3 sunVec, upVec;")
    frag = re.sub(r'^([ \t]*(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(?:float|vec[234]|mat[34])\s+)(\w+(?:\s*,\s*\w+)+)\s*;',
                  lambda m: ' '.join(f'{m.group(1).strip()} {n.strip()};' for n in m.group(2).split(',')), frag, flags=re.M)
    seen, extra, setup = set(), [], []
    for m in list(re.finditer(r'(?:(?<=;)|^)[ \t]*(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(float|vec[234]|mat[34])\s+(\w+)\s*;', frag, re.M)):
        kind, name = m.groups()
        lines = resolve(name, set(seen) | {name})
        if lines is None:
            continue
        for what, value in lines:
            if what == 'uniform' and value not in pixel_uniforms:
                extra.append(f'uniform {uniforms[value]} {value};')
            elif what == 'const' and not re.search(rf'\bconst\s+\w+\s+{value}\b', frag):
                extra.append(consts[value])
            elif what == 'function':
                if not re.search(rf'\b(?:float|int|bool|vec[234]|mat[34])\s+{value}\s*\([^;{{]*\)\s*\{{', frag):
                    extra += functions[value]
            elif what == 'local':
                setup.append(value + ';') if value + ';' not in setup else None
            elif what == 'value':
                setup.append(value)
        frag = frag.replace(m.group(0), f'{kind} {name};', 1)
    if not setup:
        return frag
    for name in {m.group(1) for line in setup if (m := re.match(r'(\w+)\s*(?:\.\w+\s*)?[-+*/]?=', line))}:
        # anything the block assigns must be an ordinary global, also a varying only needed by another one
        frag = re.sub(rf'((?:(?<=;)|^)[ \t]*)(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(float|vec[234]|mat[34])\s+{name}\s*;',
                      rf'\1\2 {name};', frag, flags=re.M)
    frag = insert_before_main(frag, ''.join(line + '\n' for line in dict.fromkeys(extra)))
    main = MAIN.search(frag)
    at = frag.index('{', main.end()) + 1
    declared = list(dict.fromkeys(line for line in setup if '=' not in line))
    block = ' '.join(declared + [line for line in setup if '=' in line])
    for line in declared:  # renamed: the pixel shader may use the same names for its own things
        name = line.split()[1].rstrip(';')
        block = re.sub(rf'(?<![.\w]){name}\b', f'falconH_{name}', block)
    return frag[:at] + ' ' + block + frag[at:]


def stray_semicolons(src):
    """A ';' on its own outside any block (after a function body, or doubled): drivers let it pass, glslang does not."""
    blank = re.sub(r'//[^\n]*|/\*(?:.|\n)*?\*/|^[ \t]*#[^\n]*', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), src, flags=re.M)
    depth, last, function, drop, stack = 0, ';', False, [], []
    for i, ch in enumerate(blank):
        if ch.isspace():
            continue
        if ch == '{':
            stack.append(last == ')')
            depth += 1
        elif ch == '}':
            depth -= 1
            function = stack.pop() if stack else False
        elif ch == ';' and depth == 0 and (last == ';' or (last == '}' and function)):
            drop.append(i)
        last = ch
    for i in reversed(drop):
        src = src[:i] + ' ' + src[i + 1:]
    return src


def drop_twins(src):
    """Removes a function whose name and parameter types an earlier one already has (its int and uint forms, made one)."""
    seen, doubled = set(), []
    for m in re.finditer(r'^[ \t]*(?:void|float|int|bool|[ib]?vec[234]|mat[234])\s+(\w+)\s*\(([^()]*)\)\s*\{', src, re.M):
        types = tuple(' '.join(a.split()[:-1]).replace('const ', '').replace('in ', '') for a in m.group(2).split(',') if a.strip())
        if (m.group(1), types) in seen:
            doubled.append((m.start(), closing(src, m.end() - 1) + 1))
        seen.add((m.group(1), types))
    for start, end in reversed(doubled):
        src = src[:start] + src[end:]
    return src


class _BitTok:
    __slots__ = ('kind', 'text', 'pre')

    def __init__(self, kind, text, pre=''):
        self.kind, self.text, self.pre = kind, text, pre


_BIT_TOKEN = re.compile(r'''
    (?P<num>0[xX][0-9a-fA-F]+[uUlL]*|(?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?[fF]?|\d+(?:[eE][+-]?\d+)?[uUlLfF]*)
  | (?P<id>[A-Za-z_][A-Za-z0-9_]*)
  | (?P<op><<=|>>=|<<|>>|<=|>=|==|!=|&&|\|\||\^\^|\+\+|--|\+=|-=|\*=|/=|%=|&=|\|=|\^=|[&|^~<>=+\-*/%!?:])
  | (?P<punct>[()\[\]{},;.])
  | (?P<other>.)
''', re.X | re.S)
_BIT_PREC = {'||': 2, '^^': 3, '&&': 4, '|': 5, '^': 6, '&': 7, '==': 8, '!=': 8,
             '<': 9, '>': 9, '<=': 9, '>=': 9, '<<': 10, '>>': 10, '+': 11, '-': 11, '*': 12, '/': 12, '%': 12}
_BIT_STOP_KW = {'return', 'if', 'else', 'for', 'while', 'do', 'switch', 'case', 'default', 'break', 'continue',
                'discard', 'struct'}


def _bit_render(tokens, all_pre=False):
    if not tokens:
        return ''
    head = tokens[0].pre + tokens[0].text if all_pre else tokens[0].text
    return head + ''.join(t.pre + t.text for t in tokens[1:])


def _bit_lex(src):
    tokens, pre, i, line_start = [], '', 0, True
    while i < len(src):
        if line_start:
            m = re.match(r'[ \t]*\#[^\n]*(?:\n|$)', src[i:])
            if m:
                tokens.append(_BitTok('pp', m.group(0), pre))
                pre, i = '', i + m.end()
                continue
        c = src[i]
        if c in ' \t\r\n':
            j = i
            while j < len(src) and src[j] in ' \t\r\n':
                j += 1
            chunk = src[i:j]
            pre += chunk
            if '\n' in chunk:
                line_start = True
            i = j
            continue
        if src.startswith('//', i):
            j = src.find('\n', i)
            j = len(src) if j < 0 else j
            pre += src[i:j]
            line_start = False
            i = j
            continue
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = len(src) if j < 0 else j + 2
            pre += src[i:j]
            if '\n' in src[i:j]:
                line_start = True
            i = j
            continue
        m = _BIT_TOKEN.match(src, i)
        kind = m.lastgroup
        tokens.append(_BitTok('op' if kind == 'other' else kind, m.group(0), pre))
        pre, i = '', m.end()
        line_start = False
    return tokens, pre


def _bit_match(tokens, start):
    """Index of the bracket closing tokens[start], or None."""
    opening = tokens[start].text
    closing_ch = {'(': ')', '[': ']', '{': '}'}[opening]
    depth = 0
    for j in range(start, len(tokens)):
        if tokens[j].kind == 'punct':
            if tokens[j].text == opening:
                depth += 1
            elif tokens[j].text == closing_ch:
                depth -= 1
                if depth == 0:
                    return j
    return None


def lower_bitwise(src):
    """ps_3_0 has no integer bit instructions: low-bit masks become modulo and shifts become division/multiplication.
    Values used this way are small non-negative counters and bit fields, where these are the same. Other bitwise
    expressions on <2^24 values (the exact range of SM3's float registers) go through small arithmetic helpers."""
    used = set()

    def operand_back(tok, prec):
        if tok.kind == 'op':
            if tok.text in ('!', '++', '--', '~'):
                return True
            return _BIT_PREC.get(tok.text, -1) > prec
        if tok.kind == 'punct':
            return tok.text == '.'
        if tok.kind == 'id':
            return tok.text not in _BIT_STOP_KW
        return tok.kind in ('num', 'atom')

    def operand_fwd(tok, prec):
        if tok.kind == 'op':
            if tok.text in ('!', '++', '--', '~'):
                return True
            return _BIT_PREC.get(tok.text, -1) > prec
        if tok.kind == 'punct':
            return tok.text == '.'
        if tok.kind == 'id':
            return tok.text not in _BIT_STOP_KW
        return tok.kind in ('num', 'atom')

    def consume_postfix(tokens, j):
        if j >= len(tokens):
            return j
        while j < len(tokens) and tokens[j].kind == 'op' and tokens[j].text in ('-', '+', '!'):
            j += 1
        if j >= len(tokens) or tokens[j].kind not in ('id', 'num', 'atom'):
            return -1
        j += 1
        while j < len(tokens):
            tok = tokens[j]
            if tok.kind == 'punct' and tok.text == '.':
                if j + 1 < len(tokens) and tokens[j + 1].kind == 'id':
                    j += 2
                    continue
                break
            if tok.kind == 'atom' or (tok.kind == 'op' and tok.text in ('++', '--')):
                j += 1
                continue
            break
        return j

    def literal(tokens):
        if len(tokens) == 1 and tokens[0].kind == 'num':
            text = tokens[0].text
            if re.fullmatch(r'(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*', text):
                return int(text.rstrip('uUlL'), 0)
        return None

    consts = {}
    for _ in range(8):
        changed = False
        for name, expr in re.findall(r'\bconst\s+(?:int|uint)\s+(\w+)\s*=\s*([^;]+);', src):
            if name in consts:
                continue
            e = re.sub(r'\b(0[xX][0-9a-fA-F]+|\d+)[uU]\b', r'\1', expr.strip())
            e = re.sub(r'\b(?:int|uint)\s*\(', '(', e)
            ok = True
            for ident in set(re.findall(r'[A-Za-z_]\w*', e)):
                if ident in consts:
                    e = re.sub(rf'\b{ident}\b', str(consts[ident]), e)
                else:
                    ok = False
                    break
            if not ok or not re.fullmatch(r'[\d\s()+\-*/%<>&|^~xXa-fA-F]+', e):
                continue
            try:
                v = eval(e.replace('/', '//'), {'__builtins__': {}}, {})
            except Exception:
                continue
            if isinstance(v, int):
                consts[name] = v
                changed = True
        if not changed:
            break

    def int_of(tokens):
        if len(tokens) != 1:
            return None
        tok = tokens[0]
        if tok.kind == 'num':
            text = tok.text
            return int(text.rstrip('uUlL'), 0) if re.fullmatch(r'(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*', text) else None
        if tok.kind == 'id':
            return consts.get(tok.text)
        if tok.kind == 'atom':
            text = tok.text.strip()
            while text.startswith('(') and text.endswith(')'):
                text = text[1:-1].strip()
            if re.fullmatch(r'-?\d+', text):
                return int(text)
            return consts.get(text)
        return None

    def signed32(v):
        v &= 0xFFFFFFFF
        return v - 0x100000000 if v >= 0x80000000 else v

    def make_binary(kind, lhs, rhs, lhs_tokens, rhs_tokens):
        lv, rv = int_of(lhs_tokens), int_of(rhs_tokens)
        if lv is not None and rv is not None:
            if kind == 'and':
                return f'({signed32(lv & rv)})'
            if kind == 'or':
                return f'({signed32(lv | rv)})'
            if kind == 'xor':
                return f'({signed32(lv ^ rv)})'
            if kind == 'shl':
                return f'({signed32(lv << rv)})' if 0 <= rv < 32 else '(0)'
            if kind == 'shr':
                return f'({signed32(lv >> rv)})' if 0 <= rv < 32 else '(0)'
        if kind == 'and':
            mask = literal(rhs_tokens)
            if mask is not None:
                if mask >= 0xFFFFFF:
                    return f'({lhs})'
                if mask == 0:
                    return '(0)'
                if (mask & (mask + 1)) == 0:
                    return f'({lhs} % {mask + 1})'
                used.add('and')
                return f'(falconBitAnd({lhs}, {mask}))'
            used.add('and')
            return f'(falconBitAnd({lhs}, {rhs}))'
        if kind == 'or':
            used.add('or')
            return f'(falconBitOr({lhs}, {rhs}))'
        if kind == 'xor':
            used.add('xor')
            return f'(falconBitXor({lhs}, {rhs}))'
        if kind == 'shl':
            n = literal(rhs_tokens)
            if n is not None:
                return f'({lhs} * {1 << n})' if n < 24 else '(0)'
            used.add('shl')
            return f'(falconShiftL({lhs}, {rhs}))'
        if kind == 'shr':
            n = literal(rhs_tokens)
            if n is not None:
                return f'({lhs} / {1 << n})' if 0 < n < 24 else (f'({lhs})' if n == 0 else '(0)')
            used.add('shr')
            return f'(falconShiftR({lhs}, {rhs}))'
        return rhs

    def lower_list(tokens):
        # innermost groups first: every parenthesised / indexed group becomes one atom for its parent
        out, i = [], 0
        while i < len(tokens):
            tok = tokens[i]
            if tok.kind == 'punct' and tok.text in ('(', '['):
                j = _bit_match(tokens, i)
                if j is not None:
                    inner = lower_list(tokens[i + 1:j])
                    text = tok.text + _bit_render(inner, True) + tokens[j].pre + tokens[j].text
                    out.append(_BitTok('atom', text, tok.pre))
                    i = j + 1
                    continue
            if tok.kind == 'punct' and tok.text == '{':
                j = _bit_match(tokens, i)
                if j is not None:
                    inner = lower_list(tokens[i + 1:j])
                    text = '{' + _bit_render(inner, True) + tokens[j].pre + '}'
                    out.append(_BitTok('block', text, tok.pre))
                    i = j + 1
                    continue
            out.append(tok)
            i += 1
        tokens = out

        # compound assignments such as `flags |= mask` become `flags = flags | mask` before the operator passes
        while True:
            idx = next((k for k, t in enumerate(tokens)
                        if t.kind == 'op' and t.text in ('|=', '&=', '^=', '<<=', '>>=')), None)
            if idx is None:
                break
            l = idx
            while l > 0:
                prev = tokens[l - 1]
                if prev.kind == 'id' and prev.text not in _BIT_STOP_KW:
                    l -= 1
                elif prev.kind == 'punct' and prev.text == '.':
                    l -= 1
                elif prev.kind == 'atom' and prev.text.startswith('['):
                    l -= 1
                else:
                    break
            r = idx + 1
            while r < len(tokens) and operand_fwd(tokens[r], 0):
                r += 1
            if l == idx or r == idx + 1:
                tokens[idx] = _BitTok('id', tokens[idx].text, tokens[idx].pre)
                continue
            op_text = {'|=': '|', '&=': '&', '^=': '^', '<<=': '<<', '>>=': '>>'}[tokens[idx].text]
            lhs = [_BitTok(t.kind, t.text, t.pre if i == 0 else '') for i, t in enumerate(tokens[l:idx])]
            copy = [_BitTok(t.kind, t.text, ' ' if i == 0 else t.pre) for i, t in enumerate(tokens[l:idx])]
            assign = _BitTok('op', '=', ' ')
            op = _BitTok('op', op_text, ' ')
            tokens[l:r] = lhs + [assign] + copy + [op] + tokens[idx + 1:r]

        # ~ binds tightest: rightmost first so `~~x` lowers cleanly
        while True:
            idx = None
            for k in range(len(tokens) - 1, -1, -1):
                if tokens[k].kind == 'op' and tokens[k].text == '~':
                    idx = k
                    break
            if idx is None:
                break
            end = consume_postfix(tokens, idx + 1)
            if end is None or end <= idx + 1:
                tokens[idx] = _BitTok('id', '~', tokens[idx].pre)
                continue
            operand = _bit_render(tokens[idx + 1:end])
            cv = int_of(tokens[idx + 1:end])
            if cv is not None:
                tokens[idx:end] = [_BitTok('atom', f'({signed32(~cv)})', tokens[idx].pre)]
                continue
            used.add('not')
            tokens[idx:end] = [_BitTok('atom', f'(falconBitNot({operand}))', tokens[idx].pre)]

        for kind, ops, prec in (('shift', ('<<', '>>'), 10), ('and', ('&',), 7), ('xor', ('^',), 6), ('or', ('|',), 5)):
            while True:
                idx = None
                for k, tok in enumerate(tokens):
                    if tok.kind == 'op' and tok.text in ops:
                        idx = k
                        break
                if idx is None:
                    break
                l = idx
                while l > 0 and operand_back(tokens[l - 1], prec):
                    l -= 1
                r = idx + 1
                while r < len(tokens) and operand_fwd(tokens[r], prec):
                    r += 1
                if l == idx or r == idx + 1:
                    tokens[idx] = _BitTok('id', tokens[idx].text, tokens[idx].pre)
                    continue
                lhs = _bit_render(tokens[l:idx])
                rhs = _bit_render(tokens[idx + 1:r])
                if kind == 'shift':
                    op_kind = 'shl' if tokens[idx].text == '<<' else 'shr'
                else:
                    op_kind = kind
                repl = make_binary(op_kind, lhs, rhs, tokens[l:idx], tokens[idx + 1:r])
                tokens[l:r] = [_BitTok('atom', repl, tokens[l].pre)]
        return tokens

    tokens, tail = _bit_lex(src)
    lowered = lower_list(tokens)
    result = _bit_render(lowered, True) + tail
    if not used:
        return result

    def overloads(name, scalar):
        text = f'int {name}(int a, int b) {{ {scalar} }}\n'
        for w in (2, 3, 4):
            cs = 'xyzw'[:w]
            text += (f'ivec{w} {name}(ivec{w} a, ivec{w} b) {{ return ivec{w}(' +
                     ', '.join(f'{name}(a.{c}, b.{c})' for c in cs) + '); }\n')
            text += (f'ivec{w} {name}(ivec{w} a, int b) {{ return ivec{w}(' +
                     ', '.join(f'{name}(a.{c}, b)' for c in cs) + '); }\n')
            text += (f'ivec{w} {name}(int a, ivec{w} b) {{ return ivec{w}(' +
                     ', '.join(f'{name}(a, b.{c})' for c in cs) + '); }\n')
        return text

    helpers = ''
    if 'and' in used:
        helpers += overloads('falconBitAnd',
                             'int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { '
                             'r += ((a - (a / 2) * 2) * (b - (b / 2) * 2)) * p; a = a / 2; b = b / 2; p = p * 2; } return r;')
    if 'or' in used:
        helpers += overloads('falconBitOr',
                             'int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { '
                             'int aa = a - (a / 2) * 2; int bb = b - (b / 2) * 2; if (aa + bb > 0) r += p; '
                             'a = a / 2; b = b / 2; p = p * 2; } return r;')
    if 'xor' in used:
        helpers += overloads('falconBitXor',
                             'int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { '
                             'int aa = a - (a / 2) * 2; int bb = b - (b / 2) * 2; if (aa != bb) r += p; '
                             'a = a / 2; b = b / 2; p = p * 2; } return r;')
    if 'shl' in used:
        helpers += overloads('falconShiftL', 'return int(float(a) * exp2(float(b)));')
    if 'shr' in used:
        helpers += overloads('falconShiftR', 'return int(floor(float(a) / exp2(float(b))));')
    if 'not' in used:
        helpers += 'int falconBitNot(int a) { return 16777215 - (a % 16777216); }\n'
        for w in (2, 3, 4):
            cs = 'xyzw'[:w]
            helpers += (f'ivec{w} falconBitNot(ivec{w} a) {{ return ivec{w}(' +
                        ', '.join(f'falconBitNot(a.{c})' for c in cs) + '); }\n')
    return declare(result, helpers)


def signed_integers(src):
    """SM3 has no unsigned integers and no bit instructions: uint becomes int, packed half/unorm values become
    two 12-bit fields in a 24-bit int (the exact range of the float registers), and bitfield operations become arithmetic."""
    # the only bit cast packs use is infinity as a float; SM3 refuses that literal, so use the largest finite float
    src = re.sub(r'\buintBitsToFloat\s*\(\s*(?:0[xX]7[fF]800000|2139095040)[uU]?\s*\)', '3.402823466e38', src)
    src = re.sub(r'\buintBitsToFloat\s*\(\s*(?:0[xX][fF][fF]800000|4286578688)[uU]?\s*\)', '-3.402823466e38', src)
    code = strip_comments(src)
    fields = re.search(r'\bbitfield(?:Insert|Extract)\b', code)
    helpers = ''
    if re.search(r'\bfloatBitsToUint\b', code):
        # Fixed point across [-1, 1] with the full 23-bit mantissa of the 24-bit float registers: packs compare
        # uintBitsToFloat(floatBitsToUint(depth)) with the depth buffer within ~1e-7, so 12 fractional bits
        # used to lose the depth markers entirely.
        helpers += ('uint falconFloatBitsToUint(float x) { return uint(clamp(floor(x * 8388607.0 + 0.5) + 8388608.0, 0.0, 16777215.0)); }\n')
        for w in (2, 3, 4):
            cs = 'xyzw'[:w]
            helpers += (f'uvec{w} falconFloatBitsToUint(vec{w} x) {{ return uvec{w}(' +
                        ', '.join(f'falconFloatBitsToUint(x.{c})' for c in cs) + '); }\n')
        src = re.sub(r'\bfloatBitsToUint\b', 'falconFloatBitsToUint', src)
    if re.search(r'\buintBitsToFloat\b', code):
        helpers += 'float falconUintBitsToFloat(uint u) { return (float(u) - 8388608.0) / 8388607.0; }\n'
        for w in (2, 3, 4):
            cs = 'xyzw'[:w]
            helpers += (f'vec{w} falconUintBitsToFloat(uvec{w} u) {{ return vec{w}(' +
                        ', '.join(f'falconUintBitsToFloat(u.{c})' for c in cs) + '); }\n')
        src = re.sub(r'\buintBitsToFloat\b', 'falconUintBitsToFloat', src)
    pack = {
        'packHalf2x16': ('uint falconPackHalf2x16(vec2 v) { int a = int(clamp(floor(v.x * 1024.0 + 2048.5), 0.0, 4095.0)); '
                         'int b = int(clamp(floor(v.y * 1024.0 + 2048.5), 0.0, 4095.0)); return uint(a * 4096 + b); }\n'),
        'unpackHalf2x16': ('vec2 falconUnpackHalf2x16(uint u) { return vec2((float(u / 4096) - 2048.0) / 1024.0, '
                           '(float(u % 4096) - 2048.0) / 1024.0); }\n'),
        'packUnorm2x16': ('uint falconPackUnorm2x16(vec2 v) { int a = int(floor(clamp(v.x, 0.0, 1.0) * 4095.0 + 0.5)); '
                          'int b = int(floor(clamp(v.y, 0.0, 1.0) * 4095.0 + 0.5)); return uint(a * 4096 + b); }\n'),
        'unpackUnorm2x16': ('vec2 falconUnpackUnorm2x16(uint u) { return vec2(float(u / 4096), float(u % 4096)) / 4095.0; }\n'),
        'packUnorm4x8': ('uint falconPackUnorm4x8(vec4 v) { ivec4 q = ivec4(floor(clamp(v, 0.0, 1.0) * 63.0 + 0.5)); '
                         'return uint(q.x * 262144 + q.y * 4096 + q.z * 64 + q.w); }\n'),
        'unpackUnorm4x8': ('vec4 falconUnpackUnorm4x8(uint u) { return vec4(float((u / 262144) % 64), float((u / 4096) % 64), '
                           'float((u / 64) % 64), float(u % 64)) / 63.0; }\n'),
    }
    for name, body in pack.items():
        if re.search(rf'\b{name}\b', code):
            helpers += body
            src = re.sub(rf'\b{name}\b', 'falcon' + name[0].upper() + name[1:], src)
    if helpers:
        src = declare(src, helpers)
    src = re.sub(r'\buint\b', 'int', re.sub(r'\buvec([234])\b', r'ivec\1', src))
    src = re.sub(r'\b(\d+|0x[0-9a-fA-F]+)[uU]\b', r'\1', src)
    src = drop_twins(src)
    src = lower_bitwise(src)
    if not fields:
        return src
    helpers = ('int falconBfe(int v, int o, int n) { return (v / int(exp2(float(o)) + 0.5)) % int(exp2(float(n)) + 0.5); }\n'
               'int falconBfi(int b, int i, int o, int n) { int p = int(exp2(float(o)) + 0.5); '
               'return b + ((i % int(exp2(float(n)) + 0.5)) - falconBfe(b, o, n)) * p; }\n')
    helpers += ''.join(f'ivec{w} falconBfe(ivec{w} v, int o, int n) {{ return ivec{w}(' +
                       ', '.join(f'falconBfe(v.{c}, o, n)' for c in 'xyzw'[:w]) + '); }\n' for w in (2, 3, 4))
    src = re.sub(r'\bbitfieldExtract\b', 'falconBfe', re.sub(r'\bbitfieldInsert\b', 'falconBfi', src))
    return declare(src, helpers)


def rewrite_switches(src):
    """ps_3_0 rejects HLSL switch: packs that use it mostly have `case N: return expr;` tables, turned into ifs."""
    counter = 0
    at = 0
    pattern = re.compile(r'\bswitch\s*\(([^()]*)\)\s*\{')
    while True:
        m = pattern.search(src, at)
        if not m:
            return src
        start = m.start()
        open_at = m.end() - 1
        end = closing(src, open_at)
        inner = src[open_at + 1:end]
        labels = list(re.finditer(r'\b(?:case\s+([^:]+?)\s*:|default\s*:)', inner))
        if not labels:
            at = end + 1
            continue
        parts, default, ok = [], None, True
        for i, label in enumerate(labels):
            stop = labels[i + 1].start() if i + 1 < len(labels) else len(inner)
            chunk = inner[label.end():stop].strip()
            if not re.fullmatch(r'return\b[^;]*;', chunk):
                ok = False
                break
            if label.group(1) is None:
                default = chunk
            else:
                parts.append((label.group(1), chunk))
        if not ok or not parts:
            at = end + 1
            continue
        name = f'falconSwitch{counter}'
        counter += 1
        code = '{ int ' + name + ' = int(' + m.group(1) + '); '
        code += ' '.join(('if' if i == 0 else 'else if') + f' ({name} == int({label})) {{ {chunk} }}'
                         for i, (label, chunk) in enumerate(parts))
        if default is not None:
            code += f' else {{ {default} }}'
        code += ' }'
        src = src[:start] + code + src[end + 1:]
        at = start + len(code)


def raw_lightmap(src):
    """As in Iris, gl_MultiTexCoord1 is the raw light (0..240) and gl_TextureMatrix[1] brings it to 0..1. Falcon hands
    out the normalised value with identity matrices: packs that divide by 240 themselves (Bliss) got almost no light."""
    src, found = re.subn(r'(#define gl_MultiTexCoord1 vec4\()([^\n]*?) \* 0\.9375 \+ 0\.03125(?:, ([^\n]*?) \* 0\.9375 \+ 0\.03125)?(, 0\.0, 1\.0\))',
                         lambda m: m[1] + f'{m[2]} * 240.0' + (f', {m[3]} * 240.0' if m[3] else '') + m[4], src)
    if found:
        lightmap = ('mat4(vec4(0.00390625, 0.0, 0.0, 0.0), vec4(0.0, 0.00390625, 0.0, 0.0), '
                    'vec4(0.0, 0.0, 0.00390625, 0.0), vec4(0.03125, 0.03125, 0.03125, 1.0))')
        src = src.replace('mat4[4](mat4(1.0), mat4(1.0),', f'mat4[4](mat4(1.0), {lightmap},')
    return src


def mask_waving(src):
    """A waving vertex shader guards its displacement with a block-id test (`if (mc_Entity.x == N || ...)`) around
    the call, but the translated branch can still run for other ids. Multiply the call's result by a 0/1 mask
    built from the ids of the guard condition that wraps that call, as a branch-free product."""
    if 'mc_Entity' not in src or not re.search(r'\bvec3\s+calcMove\w+\s*\(', src):
        return src
    calls = [m for m in re.finditer(r'\bcalcMove[A-Z]\w*\s*\(', src) if not re.search(r'\bvec3\s+$', src[:m.start()])]
    ids = set()
    for m in calls:
        # the nearest if (...) whose closing parenthesis comes before the call is its guard
        guard = None
        for cond in re.finditer(r'\bif\s*\(', src[:m.start()]):
            open_at = cond.end() - 1
            end = closing(src, open_at)
            if end < m.start():
                guard = (open_at, end)
        if guard:
            ids.update(int(n) for n in re.findall(r'\bmc_Entity\s*\.\s*x\s*==\s*(\d+)', src[guard[0]:guard[1] + 1]))
    if not ids:
        return src
    for m in reversed(calls):
        end = closing(src, m.end() - 1) + 1
        src = src[:m.start()] + f'({src[m.start():end]} * falconWaveMask(mc_Entity.x))' + src[end:]
    mask = ' + '.join(f'step(abs(id - {n}.0), 0.5)' for n in sorted(ids))
    return declare(src, f'float falconWaveMask(float id) {{ return {mask}; }}\n')


def _replace_indexed(src, name, make):
    """Replaces `name[expr]` (balanced brackets) with make(expr)."""
    out, at = [], 0
    pattern = re.compile(rf'(?<![.\w]){re.escape(name)}\s*\[')
    while True:
        m = pattern.search(src, at)
        if not m:
            out.append(src[at:])
            return ''.join(out)
        open_at = m.end() - 1
        end = closing(src, open_at)
        out.append(src[at:m.start()])
        out.append(make(src[open_at + 1:end]))
        at = end + 1


def _has_uniform(src, name):
    return bool(re.search(rf'\buniform\b[^;{{}}]*\b{re.escape(name)}\b', src))


def lower_ssbo(src, notes):
    """Storage buffers do not exist on D3D9. Their read-only tables become deterministic fallbacks:
    the shadow-warp table becomes the identity warp, the frame state is rebuilt from standard uniforms
    in main(), and other fields read as zero."""
    block = re.compile(r'layout\s*\(\s*std430[^)]*\)\s*[^;{}]*?\bbuffer\b[^{]*\{(.*?)\}\s*(?:\w+\s*)?;', re.S)
    globals_, inits = [], []
    for m in reversed(list(block.finditer(src))):
        body = m.group(1)
        fields = [(t.strip(), n) for t, n in re.findall(r'([A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)?)\s+(\w+)\s*(?:\[[^\]]*\])?\s*;', body)]
        names = [n for _, n in fields]
        src = src[:m.start()] + src[m.end():]
        if 'frameSunLight' in names:
            for typ, name in fields:
                globals_.append(f'{typ} {name};\n')
            def uni(name, fallback):
                return name if _has_uniform(src, name) else fallback
            up = uni('upPosition', 'vec3(0.0, 1.0, 0.0)')
            sun = uni('sunPosition', 'vec3(0.0, 1.0, 0.0)')
            moon = uni('moonPosition', 'vec3(0.0, -1.0, 0.0)')
            rain = uni('rainStrength', '0.0')
            inits.append(
                f"vec3 falconSUp = normalize({up}); vec3 falconSSun = normalize({sun}); vec3 falconSMoon = normalize({moon}); "
                f"float falconSSunAlt = dot(falconSSun, falconSUp); float falconSRain = {rain}; "
                "float falconSDay = smoothstep(-0.12, 0.18, falconSSunAlt); "
                "frameSunView = vec4(falconSSun, falconSSunAlt); frameMoonView = vec4(falconSMoon, dot(falconSMoon, falconSUp)); "
                "frameUpView = vec4(falconSUp, max(falconSDay, 0.05)); "
                "frameSunLight = vec4(vec3(1.0, 0.94, 0.84) * (0.95 * falconSDay * (1.0 - 0.55 * falconSRain)), 0.68); "
                "frameMoonLight = vec4(vec3(0.06, 0.08, 0.14) * (0.8 * (1.0 - falconSDay)), 0.08); "
                "frameSkyAmbient = vec4(mix(vec3(0.03, 0.045, 0.09), vec3(0.34, 0.45, 0.68), falconSDay) * (1.0 - 0.45 * falconSRain), 0.35); "
                "frameShadowSelection = vec4(falconSDay > 0.4 ? 1.0 : 0.0, 1.0, mix(0.10, 1.0, falconSDay), mix(0.34, 0.12, falconSDay)); "
                "frameWeatherDayA = vec4(0.42, 0.0, 0.35, 0.25); frameWeatherDayB = vec4(1.0, 1.0, 1.0, 1.0); frameWeatherDrift = vec4(0.0); "
            )
        elif 'shadowCurve' in names:
            # linear identity distortion table: cell index i maps to i/512-1 with slope 1
            src = re.sub(r'\bshadowRows\b', 'mat2(1.0, 0.0, 0.0, 1.0)', src)
            src = _replace_indexed(src, 'shadowCurve',
                                   lambda e: f'falconSSShadowCurve({e})')
            src = _replace_indexed(src, 'shadowShapePrefix', lambda e: '0u')
            src = _replace_indexed(src, 'shadowDemand', lambda e: 'uvec2(0u)')
            src = _replace_indexed(src, 'shadowPeaks', lambda e: '0u')
            globals_.append('vec2 falconSSShadowCurve(int i) { float k = float(i - (i / 1024) * 1024); return vec2(k / 512.0 - 1.0, 1.0); }\n')
        else:
            for typ, name in fields:
                if name in src:
                    if re.search(rf'(?<![.\w]){re.escape(name)}\s*\[', src):
                        zero = {'uint': '0u', 'int': '0', 'uvec2': 'uvec2(0u)', 'uvec3': 'uvec3(0u)', 'uvec4': 'uvec4(0u)',
                                'vec2': 'vec2(0.0)', 'vec3': 'vec3(0.0)', 'vec4': 'vec4(0.0)'}.get(typ, '0')
                        src = _replace_indexed(src, name, lambda e, z=zero: z)
                    src = re.sub(rf'(?<![.\w]){re.escape(name)}\s*\.\s*length\s*\(\s*\)', '0', src)
                    notes.append(f'SSBO field {name} reads fallback zero')
        if not names:
            notes.append('unparsed SSBO block')
    if globals_:
        src = declare(src, ''.join(globals_))
    if inits:
        src = re.sub(r'(?m)^([ \t]*void\s+main\s*\(\s*(?:void)?\s*\)\s*\{)', lambda m: m.group(1) + ' ' + ''.join(inits), src, count=1)
    return src


def lower_images(src, notes):
    """image2D/uimage2D become reads of the matching sampler when one exists; stores and atomics are dropped."""
    decl = re.compile(r'^[ \t]*layout\s*\([^)]*\)\s*(?:(?:coherent|writeonly|readonly|volatile|uniform)\s+)*([ui]?image2D)\s+(\w+)\s*;[ \t]*\n?', re.M)
    images = {name: kind for kind, name in decl.findall(src)}
    if not images:
        return src
    samplers = {n.strip() for names in re.findall(r'\buniform\s+(?:(?:highp|mediump|lowp)\s+)?[ui]?sampler2D\s+([\w\s,]+);', src)
                for n in names.split(',')}
    src = decl.sub('', src)
    mapped = {}
    for name, kind in images.items():
        cand = None
        if name.startswith('img') and name[3:]:
            cand = name[3].lower() + name[4:]
        elif name.startswith('colorimg'):
            cand = 'colortex' + name[8:]
        if cand not in samplers and name.startswith('img') and name[3:]:
            # packs often prefix the custom-image sampler ("imgSky" read through "foxySky")
            suffix = name[3:].lower()
            matches = sorted(s for s in samplers if s.lower().endswith(suffix))
            if len(matches) == 1:
                cand = matches[0]
        if cand and cand in samplers:
            mapped[name] = cand
        else:
            notes.append(f'image {name} reads fallback zero')

    def zero(kind):
        return {'uimage2D': 'uvec4(0u)', 'iimage2D': 'ivec4(0)', 'image2D': 'vec4(0.0)'}[kind]

    for m in reversed(list(re.finditer(r'\b(imageLoad|imageStore|imageAtomic\w*)\s*\(', src))):
        fn = m.group(1)
        open_at = m.end() - 1
        end = closing(src, open_at)
        args = split_args(src[open_at + 1:end])
        name = args[0].strip()
        kind = images.get(name, 'image2D')
        if fn == 'imageLoad':
            if name in mapped:
                fetch = f'texelFetch({mapped[name]}, {args[1].strip()}, 0)'
                repl = {'uimage2D': f'uvec4({fetch})', 'iimage2D': f'ivec4({fetch})', 'image2D': fetch}[kind]
            else:
                repl = zero(kind)
        elif fn == 'imageStore':
            repl = f'falconImageNoop({args[2].strip()})'
        else:
            repl = 'falconImageNoop(0)'
            notes.append(f'{fn}({name}) dropped')
        src = src[:m.start()] + repl + src[end + 1:]

    def size(m):
        return 'ivec2(int(viewWidth), int(viewHeight))'
    if re.search(r'\bimageSize\s*\(', src):
        src = re.sub(r'\bimageSize\s*\(\s*\w+\s*\)', size, src)
        moved = []
        for name in ('viewWidth', 'viewHeight'):
            decl = re.compile(rf'^[ \t]*uniform\s+(?:(?:lowp|mediump|highp)\s+)?(?:float|int)\s+{name}\s*;[ \t]*\n?', re.M)
            m = decl.search(src)
            if m:
                moved.append(m.group(0).strip() + '\n')
                src = src[:m.start()] + src[m.end():]
            else:
                moved.append(f'uniform float {name};\n')
        # helpers sit right below the header: bring the view size declarations there too
        src = declare(src, ''.join(moved))
    helpers = 'void falconImageNoop(vec4 v) {}\nvoid falconImageNoop(ivec4 v) {}\nvoid falconImageNoop(int v) {}\n'
    if 'falconImageNoop' in src:
        src = declare(src, helpers)
    return src


def trim_outputs(src):
    """D3D9 has four MRT slots: outputs beyond location 3 stay as plain globals (their writes still compile)."""
    def repl(m):
        return m.group(0) if int(m.group(2)) < 4 else m.group(1)
    return re.sub(r'^([ \t]*)layout\s*\(\s*location\s*=\s*(\d+)\s*\)\s*out\s+', repl, src, flags=re.M)


def sm3_loop_bounds(hlsl):
    """ps_3_0 has to unroll every loop: runtime-sized bounds become the smallest literal branch of `cond ? a : b`."""
    def header(m):
        return re.sub(r'\(\s*[^()?:;]+?\?\s*(\d+)\s*:\s*(\d+)\s*\)',
                      lambda t: str(min(int(t.group(1)), int(t.group(2)))), m.group(0))
    return re.sub(r'for\s*\([^{};]*;[^;{}]*;[^{}]*\)', header, hlsl)


def fix_glsl(src, stage, clip_varying, notes):
    if stage == 'frag':
        src = trim_outputs(src)
    """Rewrites what HLSL SM3 cannot express."""
    if re.search(r'\b(?:gl_VertexID\s*<<|imageSize|imageAtomic\w*|imageLoad|imageStore|\b[A-Za-z_]\w*\s*\[[^\]]+\]\s*\[[^\]]+\])', strip_comments(src)):
        src = re.sub(r'^#version\s+\d+(?:\s+\w+)?', '#version 430 core', src, count=1, flags=re.M)
    if re.search(r'\bu?n?pack(?:Unorm|Snorm|Half)(?:2x16|4x8)\b', strip_comments(src)):
        src = re.sub(r'^#version\s+\d+(?:\s+\w+)?', '#version 430 core', src, count=1, flags=re.M)
    src = lower_ssbo(src, notes)
    src = lower_images(src, notes)
    int_samplers = set()
    for kind, names in re.findall(r'\buniform\s+(?:lowp\s+|mediump\s+|highp\s+)?([ui])sampler2D\s+([\w\s,]+);', src):
        int_samplers.update(n.strip() for n in names.split(','))
    if int_samplers:
        src = re.sub(r'\b[ui]sampler2D\b', 'sampler2D', src)
    src = re.sub(r'#define falconCorner [^\n]*', 'layout(location = 0) in vec2 falconCorner;', src)
    if stage == 'vert':
        src = raw_lightmap(src)
        src = mask_waving(src)
    # line shaders pick a side with gl_VertexID % 2: same corner stream as below
    if re.search(r'\bgl_VertexID\s*%\s*2\b', src):
        src = declare(re.sub(r'\bgl_VertexID\s*%\s*2\b', '(int(falconCornerId) % 2)', src),
                      'layout(location = 8) in float falconCornerId;\n')
    if 'gl_VertexID & 3' in src:  # no vertex id in SM3: the renderer has to supply the corner as a stream
        src = declare(src.replace('gl_VertexID & 3', 'int(falconCornerId)'), 'layout(location = 8) in float falconCornerId;\n')
    # newer Falcon full-screen vertex shader: the same corners the renderer already streams
    corner = re.compile(r'vec2\(\s*float\(\(gl_VertexID\s*<<\s*1\)\s*&\s*2\),\s*float\(gl_VertexID\s*&\s*2\)\s*\)')
    if corner.search(src):
        src = declare(corner.sub('falconCorner', src), 'layout(location = 0) in vec2 falconCorner;\n')
    if stage == 'vert' and re.search(r'\bgl_VertexID\b', src):
        had_corner = bool(re.search(r'\bfalconCornerId\b', src))
        src = re.sub(r'\bgl_VertexID\b', 'int(falconCornerId)', src)
        if not had_corner:
            src = declare(src, 'layout(location = 8) in float falconCornerId;\n')
    # compatibility-profile output some packs still write (SEUS shadow): kept as a plain global
    if stage == 'vert' and re.search(r'\bgl_FrontColor\b', src) and not re.search(r'#define\s+gl_FrontColor\b', src):
        src = declare(re.sub(r'\bgl_FrontColor\b', 'falconFrontColor', src), 'vec4 falconFrontColor;\n')
    # a pack's own attribute with no stream behind it (MakeUp's blockEntityId) reads 0, as an unbound one does in GL;
    # left as an input it gets TEXCOORD0 too, and two inputs on one semantic spoil the vertex declaration
    if stage == 'vert':
        src = re.sub(r'^([ \t]*)(?:attribute|in)[ \t]+(float|int|vec[234])[ \t]+(\w+)[ \t]*;', r'\1\2 \3 = \2(0);', src, flags=re.M)
    src = stray_semicolons(src)
    # identifiers that collide with HLSL intrinsics once SPIRV-Cross translates the body
    src = re.sub(r'\bfrac\b', 'falconFrac', src)
    if re.search(r'\bfindLSB\s*\(', src):
        src = re.sub(r'\bfindLSB\b', 'falconFindLSB', src)
        src = declare(src, 'int falconFindLSB(int x) { for (int i = 0; i < 24; ++i) { '
                           'if ((x - (x / 2) * 2) != 0) return i; x = x / 2; } return -1; }\n')
    if re.search(r'\bfindMSB\s*\(', src):
        src = re.sub(r'\bfindMSB\b', 'falconFindMSB', src)
        src = declare(src, 'int falconFindMSB(int x) { for (int i = 23; i >= 0; --i) { '
                           'if (floor(float(x) / exp2(float(i))) >= 1.0) return i; } return -1; }\n')
    src = signed_integers(src)
    src = rewrite_switches(src)
    # BSL's shadow bias divides by NoL; where fxc can prove it is 0 the infinity it folds is refused
    src = re.sub(r'/\s*NoL\b(?!\s*[.(\[])', '/ (NoL == 0.0 ? 0.0001 : NoL)', src)
    two_argument = r'\batan\s*(?=\((?:[^(),]|\((?:[^()]|\([^()]*\))*\))*,)'
    if re.search(two_argument, src):  # atan(0, 0) on constants is a NaN that fxc refuses (GL leaves it undefined)
        src = declare(re.sub(two_argument, 'falconAtan', src),
                      'float falconAtan(float y, float x) { return atan(y, x == 0.0 && y == 0.0 ? 1.0 : x); }\n')
    # Bliss: a scatter depth above 1 turns the leaf absorption into an amplification (leaves shining red/pink)
    src = re.sub(r'(scatterDepth\s*=\s*max\(scatterDepth,\s*pow\(shadows,[^;]*;)', r'\1 scatterDepth = clamp(scatterDepth, 0.0, 1.0);', src)
    src = compare_shadows(src, notes)
    if re.search(r'\bshadow2DLod\s*\(', src):
        src = declare(re.sub(r'\bshadow2DLod\b', 'falconShadow2DLod', src),
                      'vec4 falconShadow2DLod(sampler2D s, vec3 c, float l) { return vec4(step(c.z, textureLod(s, c.xy, l).r)); }\n')
    src = explicit_lod(src)
    if re.search(r'\btextureQueryLevels\s*\(', src):
        src = re.sub(r'\btextureQueryLevels\b', 'falconQueryLevels', src)
        src = declare(src, 'int falconQueryLevels(sampler2D s) { return 1; }\n'
                           'int falconQueryLevels(sampler3D s) { return 1; }\n'
                           'int falconQueryLevels(samplerCube s) { return 1; }\n'
                           'int falconQueryLevels(sampler2DArray s) { return 1; }\n')
    if re.search(r'\bnormalize\s*\(', strip_comments(src)):
        src = re.sub(r'\bnormalize\b', 'falconNormalize', src)
        # a macro, not a function: normalize is allowed in a global const initializer, a user function is not
        src = declare(src, '#define falconNormalize(x) ((x) / max(length(x), 1e-20))\n')
    for name in re.findall(r'^[ \t]*const\s+int\s+(\w+)\s*=', src, re.M):
        src = re.sub(rf'^#define {name} \d+[ \t]*$', '', src, flags=re.M)
    if stage == 'frag' and 'gbufferModelView' in src and re.search(r'\bgl_ModelViewMatrix\b', src):
        src = re.sub(r'\bgl_ModelViewMatrix\b', 'gbufferModelView', src)
    src = src.replace('(f & 1) == 0', '(f % 2) == 0')
    src = re.sub(r'\bnew\b', 'new_', src)  # reserved in HLSL

    # texelFetch: a normalised lookup with the size of that very texture (the renderer sets falconTexel_<name>).
    # Packs often call it through their own macros (#define texelFetch2D texelFetch): resolve those first.
    for alias in re.findall(r'^[ \t]*#define[ \t]+(\w+)[ \t]+texelFetch[ \t]*$', src, re.M):
        src = re.sub(rf'^[ \t]*#define[ \t]+{alias}[ \t]+texelFetch[ \t]*$', '', src, flags=re.M)
        src = re.sub(rf'\b{alias}\b', 'texelFetch', src)
    samplers = {n.strip(): d for d, names in re.findall(r'\buniform\s+(?:(?:lowp|mediump|highp)\s+)?sampler([23])D\s+([\w\s,]+);', src)
                for n in names.split(',')}  # "uniform sampler2D a, b;" declares both
    fetched = set()
    src, params = pass_texel_sizes(src, samplers, fetched)
    dims = {n: d for d, n in re.findall(r'\bsampler([23])D\s+(\w+)', src)}

    def fetch(m):
        name = m.group(1)
        if name not in samplers and name not in params:
            notes.append(f'texelFetch({name}) not rewritten')
            return m.group(0)
        if name in samplers and name not in params:
            fetched.add(name)
        fn = 'falconFetchU' if name in int_samplers else 'falconFetch'
        return f'{fn}({name}, falconTexel_{name},'

    src = re.sub(r'\btexelFetch\s*\(\s*(\w+)\s*,', fetch, src)
    gathered = []
    at = 0
    while True:
        m = re.compile(r'\btextureGather\s*\(').search(src, at)
        if not m:
            break
        open_at = m.end() - 1
        end = closing(src, open_at)
        args = split_args(src[open_at + 1:end])
        first = args[0].strip() if args else ''
        if first in samplers and samplers[first] == '2' and len(args) in (2, 3):
            fetched.add(first)
            comp = args[2].strip() if len(args) == 3 else '0'
            repl = f'falconGatherComp({first}, {args[1].strip()}, falconTexel_{first}, {comp})'
            gathered.append(first)
        else:
            notes.append(f'textureGather({first}) not rewritten')
            repl = m.group(0)
        src = src[:m.start()] + repl + src[end + 1:]
        at = m.start() + len(repl)
    sized = set()

    def size(m):  # the level asked for is ignored: packs ask for level 0
        name = m.group(1)
        if name not in samplers and name not in params:
            notes.append(f'textureSize({name}) not rewritten')
            return m.group(0)
        if name not in params:
            fetched.add(name)
        sized.add(samplers.get(name) or dims[name])
        return f'falconSize(falconTexel_{name})'

    for alias in re.findall(r'^[ \t]*#define[ \t]+(\w+)[ \t]+textureSize[ \t]*$', src, re.M):
        src = re.sub(rf'^[ \t]*#define[ \t]+{alias}[ \t]+textureSize[ \t]*$', '', src, flags=re.M)
        src = re.sub(rf'\b{alias}\b', 'textureSize', src)
    src = re.sub(r'\btextureSize\s*\(\s*(\w+)\s*,[^()]*\)', size, src)
    if fetched or params:
        used_dims = sorted({samplers[n] for n in fetched} | {dims[n] for n in params})
        helpers = ''.join(f'vec4 falconFetch(sampler{d}D s, vec{d} texel, ivec{d} p, int l) '
                          f'{{ return textureLod(s, (vec{d}(p) + 0.5) * texel, float(l)); }}\n'
                          for d in used_dims)
        if '2' in used_dims:
            # Values up to 2^24 live in 32-bit float buffers; adding 0.5 there rounds odd integers to the
            # neighbouring even one (and fxc turns round() into exactly that), so use a tiny bias instead.
            helpers += ('ivec4 falconFetchU(sampler2D s, vec2 texel, ivec2 p, int l) '
                        '{ return ivec4(floor(falconFetch(s, texel, p, l) + 0.0001)); }\n'
                        'ivec4 falconFetchI(sampler2D s, vec2 texel, ivec2 p, int l) '
                        '{ return ivec4(floor(falconFetch(s, texel, p, l) + 0.0001)); }\n')
        if gathered:
            helpers += ('float falconGatherPick(vec4 v, int c) { return c == 1 ? v.y : (c == 2 ? v.z : (c == 3 ? v.w : v.x)); }\n'
                        'vec4 falconGatherComp(sampler2D s, vec2 uv, vec2 texel, int c) {\n'
                        '    vec2 q = uv / texel - vec2(0.5);\n'
                        '    vec2 b = floor(q) + vec2(0.5);\n'
                        '    vec4 t00 = textureLod(s, (b + vec2(0.0, 0.0)) * texel, 0.0);\n'
                        '    vec4 t10 = textureLod(s, (b + vec2(1.0, 0.0)) * texel, 0.0);\n'
                        '    vec4 t01 = textureLod(s, (b + vec2(0.0, 1.0)) * texel, 0.0);\n'
                        '    vec4 t11 = textureLod(s, (b + vec2(1.0, 1.0)) * texel, 0.0);\n'
                        '    return vec4(falconGatherPick(t00, c), falconGatherPick(t10, c), falconGatherPick(t01, c), falconGatherPick(t11, c));\n'
                        '}\n')
        helpers += ''.join(f'ivec{d} falconSize(vec{d} texel) {{ return ivec{d}(floor(1.0 / texel + 0.5)); }}\n' for d in sorted(sized))
        src = declare(src, ''.join(f'uniform vec{samplers[n]} falconTexel_{n};\n' for n in sorted(fetched)) + helpers)

    before, after = '', ''
    if stage == 'vert':
        if clip_varying:
            src = declare(src, 'out vec2 falconClipZW;\n')
            after += 'falconClipZW = gl_Position.zw; '
    else:
        if clip_varying:  # vPos only has x and y: depth and 1/w come from the vertex stage
            src = declare(re.sub(r'\bgl_FragCoord\b', 'falconFragCoord', src),
                          'in vec2 falconClipZW;\nvec4 falconFragCoord;\n')
            before += ('falconFragCoord = vec4(gl_FragCoord.xy, falconClipZW.x / falconClipZW.y * 0.5 + 0.5, '
                       '1.0 / falconClipZW.y); ')
        if FRAGDATA in src:
            before += 'falconOut0 = vec4(0.0); '  # SM3 wants COLOR0 written even by a shader that only discards
            body = src.replace(FRAGDATA, '')
            used = sorted({int(i) for i in re.findall(r'(?:irisFragData|gl_FragData)\[(\d)\]', strip_comments(body))})
            if not used or 'gl_FragColor' in src.split(FRAGDATA)[1]:
                used = sorted(set(used) | {0})
            if len(used) > 4:
                notes.append(f'{len(used)} render targets, D3D9 has 4: {used[4:]} dropped')
                used = used[:4]
            if any(i > 3 for i in used):
                notes.append(f'outputs {used} do not fit the four D3D9 targets')
                used = [i for i in used if i <= 3]
            used = list(range(max(used + [0]) + 1))
            outs = ''.join(f'layout(location = {i}) out vec4 falconOut{i};\n' for i in used)
            refs = re.findall(r'(?:irisFragData|gl_FragData)\s*\[\s*([^\]]+?)\s*\]', strip_comments(body))
            if refs and all(r.isdigit() and int(r) < len(used) for r in refs):
                # write the outputs directly: a global irisFragData[8] in HLSL costs eight temp registers
                src = src.replace(FRAGDATA, outs)
                src = re.sub(r'\b(?:irisFragData|gl_FragData)\s*\[\s*(\d+)\s*\]',
                             lambda m: f'falconOut{int(m.group(1))}', src)
            else:
                src = src.replace(FRAGDATA, 'vec4 irisFragData[8];\n' + outs)
                after += ''.join(f'falconOut{i} = irisFragData[{i}]; ' for i in used)
        elif not re.search(r'^\s*(?:layout\s*\([^)]*\)\s*)?out\s+[A-Za-z_]\w*\s+\w+\s*(?:\[[^\]]*\])?\s*;',
                           strip_comments(src), re.M):
            src = declare(src, 'layout(location = 0) out vec4 falconOut0;\n')  # a shader that only discards
            before += 'falconOut0 = vec4(0.0); '
    if stage == 'vert' and not re.search(r'\bgl_Position\b', strip_comments(src)):
        # old compatibility-profile shadow shaders relied on the fixed-function transform and never wrote it
        main = MAIN.search(src)
        if main:
            at = src.index('{', main.end()) + 1
            if re.search(r'#define\s+ftransform\b', src):
                position = 'ftransform()'
            elif all(re.search(rf'\b{name}\b', src) for name in ('projectionMatrix', 'modelViewMatrix', 'gl_Vertex')):
                position = 'projectionMatrix * modelViewMatrix * gl_Vertex'
            else:
                position = 'vec4(0.0, 0.0, 0.0, 1.0)'
            src = src[:at] + f' gl_Position = {position}; ' + src[at:]
    return wrap_main(src, before, after) if before or after else src


def zero_locals(hlsl):
    """SPIRV-Cross passes out-parameters through locals it never initialises; fxc rejects that."""
    structs = set(re.findall(r'^struct (\w+)', hlsl, re.M))
    types = r'(?:(?:float|int|uint|bool|half)(?:[1-4](?:x[1-4])?)?' + ''.join('|' + s for s in structs) + ')'
    local = re.compile(rf'^(\s+)({types}) (\w+)((?:\[\d+\])*);$')
    out, in_struct = [], False
    for line in hlsl.split('\n'):
        if line.startswith('struct '):
            in_struct = True
        elif in_struct and line.startswith('};'):
            in_struct = False
        elif not in_struct and (m := local.match(line)):
            indent, kind, name, dims = m.groups()
            line = f'{indent}{kind} {name}{dims} = ({kind}{dims})0;'
        out.append(line)
    return '\n'.join(out)


FIELD = re.compile(r'^\s*(?:(?:nointerpolation|linear|centroid|noperspective)\s+)*(\w+) (\w+)((?:\[\d+\])?) : TEXCOORD\d+;\n', re.M)


def struct_body(hlsl, name):
    m = re.search(rf'^struct {name}\n\{{\n(.*?)^\}};', hlsl, re.M | re.S)
    return m.group(1) if m else ''


def pieces(kind, name, dims):
    """A varying as (hlsl lvalue, component count, is integer) rows of at most four components."""
    m = re.fullmatch(r'(float|int|uint|bool|half)([1-4])?(?:x([1-4]))?', kind)
    base, rows, cols = m.groups()
    names = [f'{name}[{i}]' for i in range(int(dims[1:-1]))] if dims else [name]
    if cols:  # matrix
        names = [f'{n}[{r}]' for n in names for r in range(int(rows))]
        width = int(cols)
    else:
        width = int(rows or 1)
    return [(n, width, base in ('int', 'uint', 'bool')) for n in names]


def link(vs, ps, notes):
    """Matches varyings by name, drops the ones the pixel shader never reads and packs the rest into float4s."""
    outputs = {n: (t, d) for t, n, d in FIELD.findall(struct_body(vs, 'SPIRV_Cross_Output'))}
    inputs = FIELD.findall(struct_body(ps, 'SPIRV_Cross_Input'))
    code = re.sub(r'^struct .*?^\};', '', ps, flags=re.M | re.S)
    # A geometry shader can rename what it passes from vertex to fragment (SEUS PTGI's shadow pass does:
    # color <- vColor, texcoord <- vTexcoord, xnn... <- KWQ...). D3D9 has no geometry stage, so when a fragment
    # input has no vertex output of that name, look for the source the geometry shader would have copied.
    taken = {n for _, n, _ in inputs if n in outputs}
    alias = {}
    for kind, name, dims in inputs:
        if name in outputs:
            continue
        lowered = {o.lower(): o for o in outputs}
        for cand in ('v' + name[0].upper() + name[1:], 'v' + name):
            cand = lowered.get(cand.lower())
            if cand and cand not in taken and outputs[cand] == (kind, dims):
                alias[name] = cand
                taken.add(cand)
                break
        else:
            if dims:  # arrays stay zero: a geometry bridge only names scalars/vectors in practice
                continue
            same = [o for o, (t, d) in outputs.items() if (t, d) == (kind, dims) and o not in taken]
            if len(same) == 1 and not re.fullmatch(r'(?:float|int|uint|bool|half)', kind):  # non-scalar by type
                alias[name] = same[0]
                taken.add(same[0])
    used = []
    for kind, name, dims in inputs:
        rest = re.sub(rf'^static .*\b{name}(?:\[\d+\])?;$|^\s*{name}(?:\[\d+\])? = stage_input\.{name}(?:\[\d+\])?;$',
                      '', code, flags=re.M)
        if re.search(rf'(?<![.\w]){name}\b', rest):
            target = alias.get(name, name)
            if target in outputs:  # an unwritten one reads 0 and takes no register
                used.append((kind, name, target, dims))
        if name not in outputs and name not in alias:
            notes.append(f'varying {name} is not written by the vertex shader')

    def read_components(lvalue, width, base):
        """Which of x/y/z/w are ever read: all of them unless every use is a swizzle."""
        rest = re.sub(rf'^static .*\b{re.escape(base)}(?:\[\d+\])?;$|^\s*{re.escape(base)}(?:\[\d+\])? = stage_input\.{re.escape(base)}(?:\[\d+\])?;$',
                      '', code, flags=re.M)
        if lvalue != base:
            # whole matrix/array use or an index we cannot resolve: keep every piece
            if re.search(rf'(?<![.\w]){re.escape(base)}(?!\s*\[)', rest):
                return 'xyzw'[:width]
            if re.search(rf'(?<![.\w]){re.escape(base)}\s*\[\s*(?!\d+\s*\])', rest):
                return 'xyzw'[:width]
        found = set()
        for m in re.finditer(rf'(?<![.\w]){re.escape(lvalue)}(?!\w)(\.[xyzw]+)?', rest):
            if not m.group(1):
                return 'xyzw'[:width]
            found |= set(m.group(1)[1:])
        return ''.join(c for c in 'xyzw'[:width] if c in found)

    layout, at = [], 0  # (fragment lvalue, vertex output lvalue, float4 slot, components, integer)
    for kind, name, target, dims in used:
        for (lvalue, width, integer), (origin, _, _) in zip(pieces(kind, name, dims), pieces(kind, target, dims)):
            comps = read_components(lvalue, width, name)
            done = 0
            while done < len(comps):
                count = min(len(comps) - done, 4 - at % 4)
                suffix = '' if count == width else '.' + comps[done:done + count]
                layout.append((lvalue + suffix, origin + suffix, at // 4, 'xyzw'[at % 4:at % 4 + count], integer))
                done += count
                at += count
    slots = range((at + 3) // 4)
    if len(slots) > 10:
        notes.append(f'{len(slots)} packed varyings, ps_3_0 has 10')

    fields = ''.join(f'    float4 falconV{i} : TEXCOORD{i};\n' for i in range(len(slots)))

    def rewrite(hlsl, struct, variable):
        hlsl = re.sub(rf'(^struct {struct}\n\{{\n)(.*?)(^\}};)',
                      lambda m: m.group(1) + fields + FIELD.sub('', m.group(2)) + m.group(3), hlsl, flags=re.M | re.S)
        names = list(outputs) if variable == 'stage_output' else [n for _, n, _ in inputs]
        if not names:
            return hlsl
        alt = '|'.join(map(re.escape, names))
        if variable == 'stage_output':  # stores to the old per-varying fields: replaced by the packed stores below
            return re.sub(rf'^\s*stage_output\.(?:{alt})\b[^\n]*;\n', '', hlsl, flags=re.M)
        # loads from old fields: replaced by packed loads for matched varyings, or left zero for those with no writer
        return re.sub(rf'^\s*[^\n;]*\bstage_input\.(?:{alt})\b[^\n]*;\n', '', hlsl, flags=re.M)

    vs = rewrite(vs, 'SPIRV_Cross_Output', 'stage_output')
    ps = rewrite(ps, 'SPIRV_Cross_Input', 'stage_input')
    for kind, name, dims in inputs:  # inputs no stage writes (a geometry shader's unwritten outputs) are zero
        if name not in outputs and name not in alias and not dims:
            ps = re.sub(rf'^static {re.escape(kind)} {re.escape(name)};$', f'static {kind} {name} = ({kind})0;', ps, flags=re.M)

    store = ''.join(f'    stage_output.falconV{i} = (float4)0;\n' for i in range(len(slots)))
    store += ''.join(f'    stage_output.falconV{s}.{m} = {v};\n' for _, v, s, m, _ in layout)
    load = ''.join(f'    {v} = {"round" if integer else ""}(stage_input.falconV{s}.{m});\n'
                   for v, _, s, m, integer in layout)
    vs = vs.replace('    return stage_output;', store + '    return stage_output;')
    ps = re.sub(r'^(    frag_main\(\);)', lambda m: load + m.group(1), ps, flags=re.M)
    return vs, ps


def _flat_sky_gi(src, names):
    """Body for a heavy ray-traced GI integrator: a flat sky ambient driven by the lightmap and rain."""
    sky = next((name for name in ('colorSkyUp', 'colorSky', 'skyColor', 'ambientColor') if re.search(rf'\b{name}\b', src)), 'vec3(0.0)')
    wet = 'wetness' if re.search(r'\bwetness\b', src) else '0.0'
    light = names[6] if len(names) > 6 else '0.0'
    result = f'{sky} * mix({light} * {light}, (saturate({light} * 10.0) * saturate({light} * 10.0)) * 8.0, {wet}) * 0.5'
    return (f'{names[9]} = 0.0; ' if len(names) > 9 else '') + f'return {result};'


# Effects a pixel shader can live without, given up (in this order, and only as far as needed) when it does not fit the
# 32 temporary registers of ps_3_0. Functions are recognised by name AND types (some packs have obfuscated, overloaded
# names). {0}, {1}... in a body are the names of the parameters; a callable body receives (src, names).
CUTS = [
    ('volumetric fog', [
        ('vec4', 'GetVolumetricFog', 'vec3 vec2 vec3 vec3 vec3 float', '{5} = 1.0; return vec4(0.0, 0.0, 0.0, 1.0);')]),
    ('volumetric clouds', [
        ('vec4', 'renderClouds', 'vec3 vec2 vec3 vec3 vec3', '{4} = vec3(0.0); return vec4(0.0, 0.0, 0.0, 1.0);'),
        ('vec4', 'GetVolumetricClouds', 'int float float float float vec3 vec3 float float float float',
         '{2} = 1.0; return vec4(0.0);')]),
    ('ray-traced reflections', [
        ('vec4', 'G', 'float float vec3 vec3 vec3 vec3 vec3 float float', '{1} = 0.0; return vec4(0.0);')]),
    # Screen-space water reflections: a Fresnel-tinted sky/sun sheen from the parameters the reflection function
    # already receives, instead of the 30-step ray march that does not fit in ps_3_0.
    ('screen-space water reflections', [
        ('vec4', 'GetReflection',
         'vec3 vec3 vec3 vec3 float float sampler2D float float float float vec3 vec3 vec3 float',
         'vec3 r = normalize(reflect(nViewPos, normalM)); float up = clamp(r.y * 0.5 + 0.5, 0.0, 1.0); '
         'vec3 sky = mix(color * 0.35, color * 0.8 + shadowMult * 0.6, up); return vec4(sky, 1.0);')]),
    # In rain, wetness=1 darkens/occludes the sky term; lift the sky ambient with a wetness-aware boost
    # (same result as before when dry, since wetness=0) so wet surfaces keep some fill light: the wet
    # smoothness cap below stops their diffuse from being replaced by the cut reflections.
    ('ray-traced global illumination, flat sky ambient', [
        ('vec3', 'C', 'vec3 vec3 vec3 vec3 vec3 MaterialMask float vec2 float float', _flat_sky_gi),
        ('vec3', 'G', '', 'return vec3(0.0);')]),
    ('soft coloured shadow filtering and water caustics', [
        ('vec2', 'ShadowFilterSurface', 'ShadowReceiver bool float vec3',
         '{3} = vec3(1.0); return vec2(shadow2D(shadowtex1, vec3({0}.coord.xy, {0}.coord.z - {0}.bias)).x, 1.0);'),
        ('float', 'WaterCausticReceiver', 'sampler2D sampler2D mat4 mat4 vec3 vec3 float float', 'return 1.0;')]),
    ('screen-space water reflections and contact shadows', [
        ('vec4', 'TraceWaterReflection', 'vec3 vec3', 'return vec4(0.0, 0.0, 0.0, 0.0);'),
        ('vec3', 'ApplyMainOpaqueShadowContract', 'vec3 vec2 vec2 vec4 vec4 Endpoint vec2', 'return {0};')]),
    ('volumetric fog and air scattering', [
        ('VolumeSample', 'IntegrateVolume',
         'float float float float vec3 mat4 mat4 mat4 vec3 vec3 vec3 vec3 vec3 vec3 vec3 float float vec3 float float float float float',
         'VolumeSample s; s.scattering = vec3(0.0); s.transmittance = 1.0; s.spectralTransmission = vec3(1.0); return s;')]),
    ('held-item light', [
        ('vec3', 'HandheldLightContribution', 'vec3 vec3 vec3', 'return vec3(0.0);')]),
    ('cloud shadows', [
        ('float', 'FoxySurfaceCloudShadow', 'vec3 float float', 'return 1.0;')]),
    # Leaf receivers route through the ordinary surface shadow lookup instead of the leaf-specific
    # transmission model, which inlines a large call tree into the already crowded deferred shader.
    ('leaf shadow transmission', [
        ('vec4', 'ShadowEvaluateSurface', 'ShadowReceiver bool float bool float float',
         'return ShadowEvaluate({0}, {1}, {2}, {4}, {5});')]),
]

# ---- structural source transforms ---------------------------------------------------------------
# Applied to every shader by what its GLSL does (statements and function signatures), never by
# program name, so any pack with the same pattern gets the same safe fallback and a plain shader is
# left untouched. All patterns are specific enough that an unrelated program cannot match them.

WET_SMOOTHNESS_CAP = 0.65


def cap_wet_smoothness(src):
    """A surface's smoothness pushed toward 1.0 by a wetness weight (`smoothness = mix(smoothness, 1.0, <...wet...>)`)
    would become a mirror; the pack's reflection pass cannot fill it on SM3, so cap the wet boost below the
    reflection threshold to keep a damp gloss and the diffuse lighting. The weight is already 0 when dry."""
    pattern = re.compile(r'\b([A-Za-z_]\w*)\s*=\s*mix\s*\(')
    edits = []
    for m in pattern.finditer(src):
        var = m.group(1)
        if 'smoothness' not in var.lower():
            continue
        open_at = m.end() - 1
        end = closing(src, open_at)
        args = split_args(src[open_at + 1:end])
        if len(args) != 3 or args[0].strip() != var:
            continue
        if not re.fullmatch(r'1(?:\.0*)?|vec3\s*\(\s*1(?:\.0*)?\s*\)', args[1].strip()):
            continue
        weight = args[2].strip()
        if 'wet' not in weight.lower():
            continue
        semi = end + 1
        while semi < len(src) and src[semi] in ' \t':
            semi += 1
        if semi >= len(src) or src[semi] != ';':
            continue
        edits.append((m.start(), semi + 1, f'{var} = max({var}, {WET_SMOOTHNESS_CAP} * ({weight}));'))
    for start, end, text in reversed(edits):
        src = src[:start] + text + src[end:]
    return src


def patch_wet_reflection(src):
    """A cheap rain sheen where a shader mixes its lighting with a reflection buffer:
    `OUT = mix(OUT, refl, vec3(saturate(mask)))` followed by a metalness add, with wetness available and a
    reflection vector computed from the surface normal. Mix in a Fresnel-weighted sky/sun tint over those
    damp surfaces (whose smoothness was capped above) so rain reflections survive without the ray-traced pass."""
    if 'falconWet' in src or not re.search(r'\bwetness\b', src):
        return src
    reflected = re.search(r'\b([A-Za-z_]\w*)\s*=\s*normalize\s*\(\s*reflect\s*\(\s*-?\s*([A-Za-z_]\w*)\s*,\s*([A-Za-z_]\w*)\s*\)', src)
    if not reflected or not re.search(r'\b[A-Za-z_]\w*\.smoothness\b', src):
        return src
    refl_var, dir_var, normal_var = reflected.group(1), reflected.group(2), reflected.group(3)

    def nearest_field(field, at):
        found = list(re.finditer(rf'\b([A-Za-z_]\w*)\.{field}\b', src))
        return min(found, key=lambda x: abs(x.start() - at)).group(1) if found else None

    mix_pattern = re.compile(
        r'(?m)^([ \t]*)([A-Za-z_]\w*)\s*=\s*mix\s*\(\s*\2\s*,\s*([^;]+?)\s*,\s*vec3\s*\(\s*saturate\s*\(\s*([A-Za-z_]\w*)\s*\)\s*\)\s*\)\s*;')
    for m in reversed(list(mix_pattern.finditer(src))):
        indent, out = m.group(1), m.group(2)
        add = re.match(r'\s*' + re.escape(out) + r'\s*\+=\s*([^;]*\.metalness[^;]*);', src[m.end():])
        metal = re.search(r'\b([A-Za-z_]\w*)\.metalness\b', add.group(1)) if add else None
        if not metal:
            continue
        surface = nearest_field('smoothness', m.start())
        if not surface:
            continue
        water = nearest_field('water', m.start())
        if re.search(r'\bcolorSkylight\b', src) and re.search(r'\bcolorSkyUp\b', src):
            sky = 'mix(colorSkylight,colorSkyUp,0.65)'
        elif re.search(r'\bcolorSkyUp\b', src):
            sky = 'colorSkyUp'
        elif re.search(r'\bcolorSkylight\b', src):
            sky = 'colorSkylight'
        else:
            sky = 'vec3(0.0)'
        mask = [f'saturate(({surface}.smoothness-{WET_SMOOTHNESS_CAP - 0.05:.2f})*20.0)', 'saturate(wetness*1.5)',
                f'(1.0-{metal.group(1)}.metalness)']
        if water:
            mask.append(f'(1.0-step(0.5,{water}.water))')
        lines = [
            f'{indent}float falconWet = ' + '*'.join(mask) + ';',
            f'{indent}if(falconWet>0.001)',
            f'{indent}  {{',
            f'{indent}    vec3 falconRefl=normalize({refl_var});',
            f'{indent}    float falconFres=0.10+0.90*pow(1.0-saturate(dot(normalize({normal_var}),normalize({dir_var}))),5.0);',
            f'{indent}    vec3 falconSky={sky};',
        ]
        if re.search(r'\bcolorSunlight\b', src) and re.search(r'\bworldLightVector\b', src):
            lines.append(f'{indent}    falconSky+=colorSunlight*pow(saturate(dot(falconRefl,worldLightVector)),24.0)*0.25;')
        lines += [
            f'{indent}    falconSky*=mix(0.55,1.0,saturate(falconRefl.y*0.5+0.5));',
            f'{indent}    {out}=mix({out},falconSky*0.20,saturate(falconWet*falconFres*0.55));',
            f'{indent}  }}',
        ]
        src = src[:m.end()] + '\n' + '\n'.join(lines) + '\n' + src[m.end():]
    return src


# Shaders whose lighting comes from a colortex filled by GLSL compute passes have no compute stage on
# Direct3D 9 SM3: that texture stays zero, leaving indirect light and SSAO at 0 (black world) and water
# without its voxel/lpv light. The stand-ins below rebuild those terms from the gbuffer lightmap, the
# surface normal/AO and the sky palette the pack's own vertex shaders already compute.
_FALLBACK_SHADOW = '''float falconFallbackShadow(vec3 falconWorldPos, vec3 falconNormal) {
    vec4 falconClip = shadowProjection * (shadowModelView * vec4(falconWorldPos + falconNormal * 0.06, 1.0));
    vec3 falconSc = falconClip.xyz / falconClip.w * 0.5 + 0.5;
    if (any(lessThan(falconSc, vec3(0.0))) || any(greaterThan(falconSc, vec3(1.0)))) return 1.0;
    float falconSd = textureLod(shadowtex0, falconSc.xy, 0.0).r;
    return step(falconSc.z - 0.0015, falconSd);
}
'''

_FALLBACK_UNPACK = '''vec2 falconFallbackUnpack2x8(float falconData) {
    float falconBits = floor(clamp(falconData, 0.0, 1.0) * 65535.0);
    return vec2(mod(falconBits, 256.0), mod(floor(falconBits / 256.0), 256.0)) / 255.0;
}
'''

_FALLBACK_AMBIENT = _FALLBACK_SHADOW + _FALLBACK_UNPACK + '''
vec3 falconFallbackAmbient(float falconPackedLm, vec3 falconNormal, mat4x3 falconPalette, vec3 falconWorldPos, float falconVertexAO) {
    vec2 falconLm = clamp(falconFallbackUnpack2x8(falconPackedLm), 0.0, 1.0);
    float falconSky = falconLm.y * falconLm.y;
    float falconBlock = falconLm.x * falconLm.x;
    float falconUp = clamp(falconNormal.y, -1.0, 1.0);
    vec3 falconToSun = normalize(vec3(shadowModelView[0][2], shadowModelView[1][2], shadowModelView[2][2]));
    float falconFacing = clamp(dot(falconNormal, falconToSun), 0.0, 1.0);
    float falconLit = falconFallbackShadow(falconWorldPos, falconNormal);
    float falconAo = clamp(clamp(falconVertexAO, 0.0, 1.0) * clamp(falconVertexAO, 0.0, 1.0) * 0.9 + 0.1, 0.1, 1.0);
    vec3 falconAmbient = falconPalette[2] * (0.32 + 0.18 * falconUp);
    vec3 falconDirect = falconPalette[0] * falconFacing * 0.9 * falconLit + falconPalette[1] * 0.15 * (0.5 + 0.5 * falconUp) * falconLit;
    return ((falconAmbient + falconDirect) * falconSky + falconPalette[3] * falconBlock * (0.22 + 0.10 * clamp(falconUp, 0.0, 1.0))) * falconAo;
}

vec3 falconFallbackScenePos(vec2 falconUvCoord, float falconDepth) {
    // Undo the TAAU downscale (uv spans 0..scale) and jitter before unprojecting, as the pack's screenToViewSpace().
    vec2 falconNdc = falconUvCoord / __FALCON_SCALE__ * 2.0 - 1.0;
    falconNdc -= taaOffset / __FALCON_SCALE__;
    vec4 falconView = gbufferProjectionInverse * vec4(falconNdc, falconDepth * 2.0 - 1.0, 1.0);
    return (gbufferModelViewInverse * vec4(falconView.xyz / falconView.w, 1.0)).xyz;
}
'''

_FALLBACK_WATER = _FALLBACK_SHADOW + '''
vec3 falconFallbackWaterLight(vec3 falconWorldPos, vec3 falconNormal, vec2 falconLmUv, vec3 falconSkyColor, float falconOcc) {
    vec2 falconLm = clamp(falconLmUv, 0.0, 1.0);
    float falconSky = falconLm.y * falconLm.y;
    float falconUp = clamp(falconNormal.y, -1.0, 1.0);
    vec3 falconToSun = normalize(vec3(shadowModelView[0][2], shadowModelView[1][2], shadowModelView[2][2]));
    float falconFacing = clamp(dot(falconNormal, falconToSun), 0.0, 1.0);
    float falconLit = falconFallbackShadow(falconWorldPos, falconNormal);
    vec3 falconAmbient = falconSkyColor * (0.34 + 0.20 * falconUp + falconFacing * 0.55 * falconLit);
    return falconAmbient * falconSky * falconOcc;
}
'''


def insert_before_main(src, text):
    m = re.search(r'(?m)^[ \t]*void\s+main\s*\(\s*(?:void)?\s*\)\s*\{', src) or MAIN.search(src)
    return src if not m else src[:m.start()] + text + '\n' + src[m.start():]


def patch_compute_lighting(src):
    """Fragment shader reading indirect light (ReadLightSH / ProjectIrradiance on colortex5) and SSAO
    (ReadLightAux) from a compute-produced buffer: replace SSAO with 1.0 and rebuild the ambient term."""
    if 'falconFallbackAmbient' in src:
        return src
    if not (re.search(r'\bSphericalHarmonics\b', src) and re.search(r'\bReadLightSH\s*\(\s*colortex5\b', src) and
            re.search(r'\bProjectIrradiance\s*\(', src) and re.search(r'\bReadLightAux\s*\(\s*colortex5\b', src)):
        return src
    sh_var = re.search(r'\bSphericalHarmonics\s+(\w+)\s*=\s*[^;]*\bReadLightSH\s*\(\s*colortex5\b', src)
    lm_var = re.search(r'\b\w+\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*colortex1\s*,', src)
    normal_var = re.search(r'\bvec3\s+(\w+)\s*=\s*decodeNormal\s*\(', src)
    palette_var = re.search(r'\b(?:flat\s+)?in\s+mat4x3\s+(\w+)\s*;', src)
    depth_var = re.search(r'\bfloat\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*depthtex0\s*,\s*(\w+)', src)
    if depth_var:
        depth_name, uv_name = depth_var.group(1), depth_var.group(2)
    else:
        depth_match = re.search(r'\bfloat\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*depthtex0\s*\)', src)
        uv_match = re.search(r'\bin\s+vec2\s+(\w+)\s*;', src)
        depth_name = depth_match.group(1) if depth_match else None
        uv_name = uv_match.group(1) if uv_match else None
    out_var = re.search(r'\blayout\s*\(\s*location\s*=\s*0\s*\)\s*out\s+vec4\s+(\w+)\s*;', src)
    if not all((sh_var, lm_var, normal_var, palette_var, out_var, depth_name, uv_name)):
        return src
    scale = re.search(r'SphericalHarmonics\s+\w+\s*=\s*([0-9]+(?:\.[0-9]*)?)\s*!=\s*0\.5\s*\?', src)
    helpers = _FALLBACK_AMBIENT.replace('__FALCON_SCALE__', scale.group(1) if scale else '0.5')
    if not re.search(r'\buniform\b[^;{}]*\btaaOffset\b', src):
        helpers = 'uniform vec2 taaOffset;\n' + helpers
    src = insert_before_main(src, helpers)
    src = re.sub(r'\b(\w+)\s*=\s*ReadLightAux\s*\(\s*colortex5\s*,\s*ivec2\s*\(\s*gl_FragCoord\.xy\s*\)\s*\)\.y\s*;',
                 r'\1 = 1.0;', src)
    for m in reversed(list(re.finditer(r'\bProjectIrradiance\s*\(', src))):
        open_at = m.end() - 1
        end = closing(src, open_at)
        args = split_args(src[open_at + 1:end])
        if len(args) != 2 or args[0].strip() != sh_var.group(1):
            continue
        tail = re.match(r'[ \t]*\*[ \t]*(\w+)[ \t]*', src[end + 1:])
        if not tail:
            continue
        replacement = (f'falconFallbackAmbient({lm_var.group(1)}.z, {normal_var.group(1)}, {palette_var.group(1)}, '
                       f'falconFallbackScenePos({uv_name}, {depth_name}), {out_var.group(1)}.a)')
        src = src[:m.start()] + replacement + src[end + 1 + tail.end():]
    return src


def patch_compute_water_light(src):
    """A water/deferred shader calling a voxel light sampler as `getLight(position + normal * offset)`: without the
    compute voxel pass, light that water from the sky palette and shadow map instead."""
    if 'falconFallbackWaterLight' in src:
        return src
    call = re.search(r'\bgetLight\s*\(\s*(\w+)\s*\+\s*(\w+)\s*\*\s*([0-9]+(?:\.[0-9]*)?)\s*\)', src)
    palette_var = re.search(r'\b(?:flat\s+)?in\s+mat4x3\s+(\w+)\s*;', src)
    lm_var = re.search(r'\bgetBlocklightMap\s*\(\s*[^,]+,\s*(\w+)\.x\s*\)', src)
    occ_var = re.search(r'\bfloat\s+(\w*[Oo]ccl\w*)\s*=', src)
    if not (call and palette_var and lm_var and occ_var):
        return src
    sky_idx = re.search(rf'\bcube\s*\(\s*{re.escape(lm_var.group(1))}\.y\s*\)\s*\*\s*{re.escape(palette_var.group(1))}\s*\[\s*(\d+)\s*\]', src)
    index = sky_idx.group(1) if sky_idx else '2'
    pos, normal, _ = call.groups()
    replacement = (f'falconFallbackWaterLight({pos}, {normal}, {lm_var.group(1)}, '
                   f'{palette_var.group(1)}[{index}], {occ_var.group(1)})')
    src = src[:call.start()] + replacement + src[call.end():]
    return insert_before_main(src, _FALLBACK_WATER)


def structural_patches(sources):
    frag = sources['frag']
    frag = cap_wet_smoothness(frag)
    frag = patch_wet_reflection(frag)
    frag = patch_compute_lighting(frag)
    frag = patch_compute_water_light(frag)
    sources['frag'] = frag
    return sources


def cut(src, functions):
    """Replaces the body of each listed function found in src; returns the source and whether anything matched."""
    found = False
    for kind, name, types, body in functions:
        for m in reversed(list(re.finditer(rf'\b{kind}\s+{name}\s*\(([^()]*)\)\s*\{{', src))):
            params = [p.split() for p in split_args(strip_comments(m.group(1))) if p.strip() not in ('', 'void')]
            if [p[-2] for p in params] != types.split():
                continue
            names = [p[-1] for p in params]
            end = closing(src, m.end() - 1)
            text = body(src, names) if callable(body) else body.format(*names)
            src = src[:m.end()] + ' ' + text + ' ' + src[end:]
            found = True
    return src, found


def run(command, cwd):
    r = subprocess.run(command, cwd=cwd, capture_output=True, text=True, timeout=300)
    return r.returncode, r.stdout + r.stderr


def to_hlsl(source, name, out, notes):
    (out / name).write_text(source)
    rc, log = run(['glslangValidator', '-G', '--auto-map-locations', '--auto-map-bindings', '-o', f'{name}.spv', name], out)
    if rc:
        return None, ('1-glslang', next((l for l in log.splitlines() if 'ERROR' in l), log[:150]))
    rc, log = run(['spirv-cross', '--hlsl', '--shader-model', '30', '--fixup-clipspace', f'{name}.spv', '--output', f'{name}.hlsl'], out)
    if rc:
        return None, ('2-spirv-cross', log.strip().splitlines()[-1])
    return sm3_loop_bounds(zero_locals((out / f'{name}.hlsl').read_text())), None


def alias_texture(hlsl):
    # SPIRV-Cross renames a GLSL uniform named texture to _texture, which the renderer does not bind.
    # gtexture is the same block atlas there, so merge both under that name. The backend's texel-size
    # uniform must follow the sampler name: the renderer fills falconTexel_<sampler> from the bytecode
    # name, so falconTexel_texture has to become falconTexel_gtexture too (otherwise it stays zero and
    # the atlas-size maths divides by zero, turning the whole picture NaN/black).
    hlsl = re.sub(r'\b_texture\b', 'gtexture', hlsl)
    hlsl = re.sub(r'\bfalconTexel_texture\b', 'falconTexel_gtexture', hlsl)
    seen = set()
    lines = []
    for line in hlsl.splitlines(keepends=True):
        m = re.fullmatch(r'\s*uniform\s+(sampler2D\s+gtexture|float2\s+falconTexel_gtexture)\s*;\s*', line)
        if m is not None:
            if m.group(1) in seen:
                continue
            seen.add(m.group(1))
        lines.append(line)
    return ''.join(lines)


def sm3_pixel(hlsl):
    """What SPIRV-Cross writes for a pixel shader and fxc will not take in ps_3_0."""
    # discard after texture reads trips "argument pulled into unrelated predicate"; clip() is the same texkill without that
    hlsl = re.sub(r'\bdiscard;', 'clip(-1.0);', hlsl)
    # no SV_IsFrontFace: VFACE is positive for what Direct3D calls front, which is OpenGL's front in a texture laid out as OpenGL's
    hlsl = re.sub(r'\bbool gl_FrontFacing : SV_IsFrontFace;', 'float gl_FrontFacing : VFACE;', hlsl)
    return re.sub(r'= stage_input\.gl_FrontFacing;', '= stage_input.gl_FrontFacing > 0.0;', hlsl)


def emit_depth_output(hlsl):
    """Pixels whose shader reads gl_FragCoord.z (markers, reconstructed positions) need the depth buffer to match
    that value exactly: the rasterizer's interpolated depth differs from the perspective-correct clip-space
    varying by a couple of 24-bit steps, enough for packs that compare the two with ~1e-7 tolerance. Writing the
    same reconstructed z to the hardware depth output keeps both in sync."""
    if 'falconFragCoord' not in hlsl or re.search(r':\s*(?:SV_)?DEPTH\b', hlsl):
        return hlsl
    pattern = r'^(struct SPIRV_Cross_Output\n\{\n)(.*?)(^\};)'
    hlsl, n = re.subn(pattern, lambda m: m.group(1) + m.group(2) + '    float falconDepth : DEPTH;\n' + m.group(3),
                      hlsl, count=1, flags=re.M | re.S)
    if not n:
        return hlsl
    at = hlsl.rfind('return stage_output;')
    if at < 0:
        return hlsl
    start = hlsl.rfind('\n', 0, at) + 1
    indent = hlsl[start:at]
    return hlsl[:start] + indent + 'stage_output.falconDepth = falconFragCoord.z;\n' + hlsl[start:]


# ---- HLSL source transforms, tried only when a fragment does not compile as written --------------------------------
# Generic, name-independent transforms applied to the SPIR-V-Cross HLSL, in the order given by the fallback ladder:
#  * guard: a division by `float(<int>)` whose int folded to 0 makes fxc emit an internal Inf/NaN constant (X4579);
#    clamp that denominator to at least 1.
#  * getters: an immutable file-scope global assigned once at top level of frag_main from uniforms/constants becomes
#    a getter function (recomputed at each use), lowering temporary and constant register pressure.
#  * pack: scalar/vector float/int/uint/bool uniforms go into float4 registers (`// falcon-pack ...` tells the
#    renderer where each logical uniform lives) so fewer constant registers are reserved.
#  * prune: in a large block-id dispatch tree (`if (id >= N) { if (id < ...) ... }`), empty the biggest leaves
#    (contiguous statements of one branch) until the shader fits; blocks keep their base material and lighting.
SCALAR_TYPES = ('float', 'int', 'uint', 'bool')
VEC_TYPES = tuple(f'{b}{n}' for b in SCALAR_TYPES for n in (2, 3, 4))
ALL_VEC_TYPES = SCALAR_TYPES + VEC_TYPES
TYPE_ALT = '|'.join(ALL_VEC_TYPES)
HLSL_BUILTINS = set('''
float int uint bool float2 float3 float4 int2 int3 int4 uint2 uint3 uint4 bool2 bool3 bool4
float2x2 float3x3 float4x4 true false
abs acos all any asin atan atan2 ceil clamp cos cosh cross degrees determinant distance dot
exp exp2 faceforward floor fmod frac isfinite isinf isnan ldexp length lerp log log10 log2 max
min mod mul normalize pow radians reflect refract round rsqrt saturate sign sin sincos sinh smoothstep
sqrt step tan tanh transposed trunc asfloat asint asuint f32tof16 f16tof32 countbits firstbithigh firstbitlow
reversebits mix fract inversesqrt ddx ddy fwidth tex2D tex2Dlod tex2Dproj tex2Dgrad tex2Dbias
'''.split())
_NONPURE_CALL = re.compile(r'\b(?:tex2D\w*|ddx|ddy|fwidth)\w*\s*\(')


def _hlsl_code(raw):
    return raw.split('//', 1)[0]


def guard_zero_denominators(hlsl):
    return re.sub(r'/\s*float\(([^()]+)\)', lambda m: '/ max(float(' + m.group(1) + '), 1.0f)', hlsl)


def _hlsl_function_spans(lines):
    """Top-level function definitions: (name, signature line, open-brace line, close-brace line)."""
    spans, depth, current, pending = [], 0, None, None
    sig_re = re.compile(r'^(?:static\s+)?(?:[\w]+(?:\s*<[^>]*>)?)\s+(\w+)\s*\([^;]*\)\s*$')
    for i, raw in enumerate(lines):
        code = _hlsl_code(raw)
        if current is None and pending is None and depth == 0:
            m = sig_re.match(code.strip())
            if m and m.group(1) not in ('if', 'for', 'while', 'switch', 'return'):
                name = m.group(1)
                if '{' in code:
                    depth = code.count('{') - code.count('}')
                    if depth == 0:
                        spans.append((name, i, i, i))
                    else:
                        current = (name, i, i)
                    continue
                pending = (name, i)
                continue
        if pending is not None:
            if not code.strip():
                continue
            if code.lstrip().startswith('{'):
                name, sig_i = pending
                pending = None
                depth = code.count('{') - code.count('}')
                if depth == 0:
                    spans.append((name, sig_i, i, i))
                else:
                    current = (name, sig_i, i)
                continue
            pending = None
        if current is not None:
            depth += code.count('{') - code.count('}')
            if depth <= 0:
                name, sig_i, open_i = current
                spans.append((name, sig_i, open_i, i))
                current = None
    return spans


def inline_immutable_globals(hlsl):
    """Immutable pure `static T name;` globals assigned once at top level of frag_main become `T falconG_name()` getters."""
    if 'void frag_main(' not in hlsl:
        return hlsl
    lines = hlsl.split('\n')
    spans = _hlsl_function_spans(lines)
    frag = next((s for s in spans if s[0] == 'frag_main'), None)
    if frag is None:
        return hlsl
    _, sig_line, open_line, close_line = frag
    if not lines[open_line].lstrip().startswith('{') or close_line <= open_line:
        return hlsl
    body = lines[open_line + 1:close_line]
    user_funcs = {s[0] for s in spans}
    struct_names = set(re.findall(r'^\s*struct\s+(\w+)', hlsl, re.M))
    struct_fields = set()
    in_struct, depth = False, 0
    for raw in lines:
        line = _hlsl_code(raw).strip()
        if not in_struct and re.match(r'^struct\s+\w+', line):
            in_struct, depth = True, 0
        if in_struct:
            depth += line.count('{') - line.count('}')
            m = re.match(r'^(?:(?:static|const)\s+)*(?:[\w]+)\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:[:=].*)?;', line)
            if m:
                struct_fields.add(m.group(1))
            if depth <= 0 and '}' in line:
                in_struct = False
    # names that must never be rewritten: function parameters and local declarations
    blocked = set(struct_fields) | set(user_funcs)
    for _, sl, _, _ in spans:
        sig = _hlsl_code(lines[sl])
        p0, p1 = sig.find('('), sig.rfind(')')
        if p0 >= 0 and p1 > p0:
            for p in sig[p0 + 1:p1].split(','):
                toks = p.split()
                if len(toks) >= 2:
                    blocked.add(toks[-1].lstrip('*&'))
    decl_types = set(ALL_VEC_TYPES) | struct_names
    type_re = '|'.join(re.escape(t) for t in sorted(decl_types, key=len, reverse=True))
    for raw in body:
        code = _hlsl_code(raw)
        for m in re.finditer(rf'\b(?:{type_re})\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:[=;,)\[]|\s*:)', code):
            blocked.add(m.group(1))
        for m in re.finditer(r'\bfor\s*\(\s*(?:int|uint|float|bool)\s+(\w+)', code):
            blocked.add(m.group(1))
    uniform_names = set()
    for raw in lines:
        m = re.match(r'^\s*uniform\s+(?!sampler)([A-Za-z_]\w*)\s+(\w+)\s*(?:\[[^\]]*\])?\s*;', raw)
        if m:
            uniform_names.add(m.group(2))
    decl_re = re.compile(rf'^static\s+({TYPE_ALT})\s+(\w+)\s*;\s*$')
    decls = {}
    for i, raw in enumerate(lines):
        m = decl_re.match(raw.strip())
        if m:
            decls[m.group(2)] = (i, m.group(1))
    if not decls:
        return hlsl
    # top-level assignments in frag_main
    assign_order, assigns = [], {}
    depth = 0
    for j in range(open_line + 1, close_line):
        raw = lines[j]
        code = _hlsl_code(raw)
        d0 = depth
        depth += code.count('{') - code.count('}')
        if d0 != 0 or depth != 0:
            continue
        m = re.match(r'^\s*(\w+)\s*=\s*([^;]+);\s*$', code)
        if m and not m.group(2).lstrip().startswith(('if ', 'for ', 'while ')):
            assign_order.append((m.group(1), m.group(2), j))
            assigns.setdefault(m.group(1), []).append(j)
    def assignment_count(name):
        pat = re.compile(rf'(?<![.\w]){re.escape(name)}\s*(?:[-+*/%]?=|<<=|>>=|\+\+|--)(?!=)')
        decl_line = decls.get(name, (-1, ''))[0]
        ids = [idx for idx, raw in enumerate(lines) if idx != decl_line and pat.search(_hlsl_code(raw))]
        return len(ids), ids
    count_cache = {}
    def stable(name):
        if name not in count_cache:
            count_cache[name] = assignment_count(name)[0]
        return count_cache[name] == 1
    converted = {}
    first_func = min((s[1] for s in spans), default=len(lines))
    for name, expr, line_idx in assign_order:
        if name not in decls or name in converted or name in blocked or name in uniform_names:
            continue
        if decls[name][0] >= first_func or len(assigns.get(name, [])) != 1 or not stable(name):
            continue
        if _NONPURE_CALL.search(expr) or re.search(r'(?<![=!<>])=(?!=)|[+\-*/%]=(?!=)|\+\+|--', expr):
            continue
        toks = set(re.findall(r'(?<![.\w])([A-Za-z_]\w*)', expr))
        bad = False
        for tok in toks:
            if tok == name or tok in blocked or tok in user_funcs:
                bad = True
                break
            if tok in uniform_names or tok in HLSL_BUILTINS:
                continue
            if tok in decls:
                # a stable global left as-is (e.g. assigned in a branch) can be read directly by the getter
                if not stable(tok) or decls[tok][0] >= first_func:
                    bad = True
                    break
                continue
            bad = True
            break
        if bad:
            continue
        pat = re.compile(rf'(?<![.\w]){re.escape(name)}(?!\w)')
        if any(pat.search(_hlsl_code(lines[j])) for j in range(open_line + 1, line_idx)):
            continue
        converted[name] = (decls[name][1], expr, line_idx, decls[name][0])
    if not converted:
        return hlsl
    def dep_names(expr):
        return {t for t in re.findall(r'(?<![.\w])([A-Za-z_]\w*)', expr) if t in converted}
    # Getters must be defined before the getters they call: emit in dependency order; break any cycle by
    # leaving its earliest-assigned member as a plain global assigned in frag_main.
    order = []
    remaining = set(converted)
    while remaining:
        ready = [n for n in remaining if not (dep_names(converted[n][1]) & remaining) - {n}]
        if not ready:
            victim = min(remaining, key=lambda n: converted[n][2])
            converted.pop(victim)
            remaining.discard(victim)
            if not converted:
                return hlsl
            order = [n for n in order if n in converted]
            continue
        for n in sorted(ready, key=lambda n: converted[n][2]):
            order.append(n)
            remaining.discard(n)
    def rewrite(text):
        for n in converted:
            text = re.sub(rf'(?<![.\w]){re.escape(n)}(?!\w)', f'falconG_{n}()', text)
        return text
    defs = []
    for n in order:
        typ, expr, li, di = converted[n]
        defs.append(f'{typ} falconG_{n}()\n{{\n    return ({rewrite(expr)});\n}}\n')
    remove = set()
    for typ, expr, li, di in converted.values():
        remove.add(li)
        remove.add(di)
    out, inserted = [], False
    for i, raw in enumerate(lines):
        if not inserted and i == first_func:
            out.append('\n'.join(defs))
            inserted = True
        if i in remove:
            continue
        if raw.lstrip().startswith('#'):
            out.append(raw)
            continue
        code = _hlsl_code(raw)
        if converted:
            comment = ('//' + raw.split('//', 1)[1]) if '//' in raw else ''
            raw = rewrite(code) + comment
        out.append(raw)
    if not inserted:
        out.extend(defs)
    return '\n'.join(out)


def pack_primitive_uniforms(hlsl):
    """Pack scalar/vector primitive uniforms into float4 registers; leave `// falcon-pack <pack> <offset> <n> <name>` lines."""
    if '// falcon-pack ' in hlsl:
        return hlsl
    lines = hlsl.split('\n')
    decl_re = re.compile(r'^(\s*)uniform\s+(float|int|uint|bool)([234])?\s+(\w+)(?:\s*=\s*[^;]+)?\s*;\s*$')
    decls = []
    for i, raw in enumerate(lines):
        m = decl_re.match(raw)
        if not m:
            continue
        base, n, name = m.group(2), int(m.group(3)) if m.group(3) else 1, m.group(4)
        if name.startswith('falconPack') or n == 4:
            continue
        decls.append((i, base, n, name))
    if not decls:
        return hlsl
    decl_lines = {d[0] for d in decls}
    code_only = '\n'.join(_hlsl_code(l) for i, l in enumerate(lines) if i not in decl_lines)
    used = [d for d in decls if re.search(rf'(?<![.\w]){re.escape(d[3])}(?!\w)', code_only)]
    if not used:
        return hlsl
    comments, new_decls, repl = [], [], {}
    for base in SCALAR_TYPES:
        group = sorted((d for d in used if d[1] == base), key=lambda d: (-d[2], d[3]))
        packs = []
        for _, _, n, name in group:
            placed = False
            for pack in packs:
                for off in range(0, 5 - n):
                    mask = ((1 << n) - 1) << off
                    if pack['used'] & mask:
                        continue
                    pack['used'] |= mask
                    pack['items'].append((name, n, off))
                    placed = True
                    break
                if placed:
                    break
            if not placed:
                packs.append({'used': (1 << n) - 1, 'items': [(name, n, 0)]})
        prefix = 'falconPack' + base[0].upper()
        for k, pack in enumerate(packs):
            pname = f'{prefix}{k}'
            new_decls.append(f'uniform float4 {pname};')
            for name, n, off in pack['items']:
                comments.append(f'// falcon-pack {pname} {off} {n} {name}')
                sw = ''.join('xyzw'[off + j] for j in range(n))
                if base == 'float':
                    expr = pname if n == 4 else f'{pname}.{sw}'
                elif base == 'int':
                    expr = f'int({pname}.{sw})' if n == 1 else f'int{n}({pname}.{sw})'
                elif base == 'uint':
                    expr = f'uint({pname}.{sw})' if n == 1 else f'uint{n}({pname}.{sw})'
                else:
                    if n == 1:
                        expr = f'({pname}.{sw} != 0.0f)'
                    else:
                        expr = f'({pname}.{sw} != float{n}(' + ', '.join(['0.0f'] * n) + '))'
                repl[name] = expr
    header = '\n'.join(comments + new_decls) + '\n'
    pats = {n: re.compile(rf'(?<![.\w]){re.escape(n)}(?!\w)') for n in repl}
    out = []
    for i, raw in enumerate(lines):
        if i in decl_lines:
            continue
        if raw.lstrip().startswith('#'):
            out.append(raw)
            continue
        code = _hlsl_code(raw)
        for name, pat in pats.items():
            code = pat.sub(lambda m, e=repl[name]: e, code)
        comment = ('//' + raw.split('//', 1)[1]) if '//' in raw else ''
        out.append(code + comment)
    return header + '\n'.join(out)


def prune_material_dispatch(hlsl, threshold):
    """Empty the largest leaves (chunks of statements belonging to one block-id branch) of the block-id dispatch tree."""
    src = hlsl
    root = None
    for m in re.finditer(r'\bif\s*\(\s*([A-Za-z_]\w*)\s*(?:>=|>)\s*\d+\s*\)\s*\{', src):
        var = m.group(1)
        open_at = m.end() - 1
        end = closing(src, open_at)
        if end <= open_at:
            continue
        body = src[open_at:end + 1]
        if len(body) < 2000:
            continue
        comps = len(re.findall(rf'\b{re.escape(var)}\s*(?:<=|>=|<|>|==|!=)\s*\d+', body))
        if comps < 8:
            continue
        if root is None or len(body) > root[0]:
            root = (len(body), var, open_at, end)
    if root is None:
        return hlsl
    _, var, root_open, root_close = root
    def skip_ws(i):
        while i < len(src) and src[i] in ' \t\r\n':
            i += 1
        return i
    def find_block(open_at):
        depth = 0
        for j in range(open_at, len(src)):
            if src[j] == '{':
                depth += 1
            elif src[j] == '}':
                depth -= 1
                if depth == 0:
                    return j
        return len(src) - 1
    leaves = []
    cond_re = re.compile(rf'{re.escape(var)}\s*(?:<|>|<=|>=|==|!=)\s*\d+')
    def scan(a, b):
        i = skip_ws(a + 1)
        chunk_start, decisions = i, []
        while i < b:
            if src.startswith('if', i) and not (i + 2 < len(src) and (src[i + 2].isalnum() or src[i + 2] == '_')):
                p = src.find('(', i)
                depth, j = 0, p
                while j < len(src):
                    if src[j] == '(':
                        depth += 1
                    elif src[j] == ')':
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                cond = src[p + 1:j].strip()
                bb = skip_ws(j + 1)
                if bb < b and src[bb] == '{':
                    bend = find_block(bb)
                    k = skip_ws(bend + 1)
                    eopen = eclose = None
                    if k < b and src.startswith('else', k):
                        mm = skip_ws(k + 4)
                        if mm < b and src[mm] == '{':
                            eopen = mm
                            eclose = find_block(mm)
                    if cond_re.fullmatch(cond):
                        if i > chunk_start:
                            leaves.append((chunk_start, i))
                        decisions.append((bb, bend, eopen, eclose))
                        endpos = eclose if eopen is not None else bend
                        i = skip_ws(endpos + 1)
                        chunk_start = i
                        continue
                    endpos = eclose if eopen is not None else bend
                    i = skip_ws(endpos + 1)
                    continue
            ob = src.find('{', i)
            sc = src.find(';', i)
            if sc != -1 and (ob == -1 or sc < ob):
                i = skip_ws(sc + 1)
            elif ob != -1 and ob < b:
                i = skip_ws(find_block(ob) + 1)
            else:
                break
        if i > chunk_start:
            leaves.append((chunk_start, b))
        for bb, bend, eopen, eclose in decisions:
            scan(bb, bend)
            if eopen is not None:
                scan(eopen, eclose)
    scan(root_open, root_close)
    k = skip_ws(root_close + 1)
    if src.startswith('else', k):
        mm = skip_ws(k + 4)
        if mm < len(src) and src[mm] == '{':
            scan(mm, find_block(mm))
    chosen = []
    for cs, ce in leaves:
        body = src[cs:ce]
        if body.strip() and body.count('\n') > threshold:
            chosen.append((cs, ce, body.count('\n')))
    for cs, ce, n in sorted(chosen, key=lambda x: -x[0]):
        src = src[:cs] + '\n' * n + src[ce:]
    return src


def apply_hlsl_transforms(hlsl, xform):
    for op in xform or ():
        if op == 'guard':
            hlsl = guard_zero_denominators(hlsl)
        elif op == 'getters':
            hlsl = inline_immutable_globals(hlsl)
        elif op == 'pack':
            hlsl = pack_primitive_uniforms(hlsl)
        elif isinstance(op, tuple) and op[0] == 'prune':
            hlsl = prune_material_dispatch(hlsl, op[1])
    return hlsl


def read_source_raw(path):
    """The GLSL source as the renderer hashes it: no newline translation (a lone CR is stripped by cache_name,
    while text-mode reads would turn it into an extra LF and give a different cache name)."""
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        return f.read()


def cache_name(vertex, fragment):
    """FNV-1a of both GLSL sources: how the renderer finds a translation (FALCON_D3D9_PACK_CACHE)."""
    h = 0xCBF29CE484222325
    for source in (vertex, fragment):
        for byte in source.replace('\r', '').encode() + b'\xff':
            h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f'{h:016x}'


def translate(program, dump, out, hoist=False, cuts=(), xform=()):
    sources = {e: (dump / f'{program}.{e}').read_text() for e in ('vert', 'frag')}
    for functions in cuts:
        sources['frag'] = cut(sources['frag'], functions)[0]
    sources = structural_patches(sources)
    if hoist:
        sources['frag'] = hoist_constants(sources['vert'], sources['frag'])
    clip = needs_frag_depth(sources['frag'])
    hlsl, status, notes = {}, {}, []
    for stage, source in sources.items():
        hlsl[stage], error = to_hlsl(fix_glsl(source, stage, clip, notes), f'{program}.{stage}', out, notes)
        if error:
            status[f'{program}.{stage}'] = error
        elif re.search(r'^\s*uniform\s+sampler2D\s+texture\s*;', source, re.M):
            hlsl[stage] = alias_texture(hlsl[stage])
    if hlsl['vert'] and hlsl['frag']:
        hlsl['vert'], hlsl['frag'] = link(hlsl['vert'], hlsl['frag'], notes)
        if not hoist and any('packed varyings' in n for n in notes):  # too many for ps_3_0: again, with less to pass on
            return translate(program, dump, out, True, cuts, xform)
    if clip and hlsl['frag']:
        hlsl['frag'] = emit_depth_output(hlsl['frag'])
    for stage, text in hlsl.items():
        if text:
            if stage == 'vert':  # the renderer draws upside down into textures, to lay them out as OpenGL does
                flipped = text.replace('gl_Position.y = gl_Position.y + gl_HalfPixel.y', 'gl_Position.y = gl_Position.y * falconFlipY + gl_HalfPixel.y')
                if flipped != text:
                    text = 'uniform float falconFlipY;\n' + flipped
            if stage == 'frag':
                text = sm3_pixel(text)
                if xform:
                    text = apply_hlsl_transforms(text, xform)
                    notes.append(f'{program}: hlsl transforms {", ".join(op[0] if isinstance(op, tuple) else op for op in xform)}')
            (out / f'{program}.{stage}.hlsl').write_text('// falcon-hlsl\n' + text)
    return status, [f'{program}: {n}' for n in notes]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dump', type=pathlib.Path)
    ap.add_argument('out', type=pathlib.Path)
    ap.add_argument('fxc')
    ap.add_argument('-j', type=int, default=2)
    ap.add_argument('--cache', type=pathlib.Path, help='also write what the renderer looks up (complete programs only)')
    ap.add_argument('--timeout', type=int, default=600)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    programs = sorted({p.stem for p in args.dump.glob('*.frag')})
    status, notes = {}, []
    with futures.ThreadPoolExecutor(args.j) as pool:
        for s, n in pool.map(lambda p: translate(p, args.dump, args.out), programs):
            status.update(s)
            notes += n
        todo = [f'{p}.{e}' for p in programs for e in ('vert', 'frag') if f'{p}.{e}' not in status]
        def run(name, extra, limit=None):
            """One compile: (stage, message), or None when the compiler gave no answer (too slow, or it crashed)."""
            # Output goes to a file, not a pipe: Wine's background server inherits a pipe and keeps it open.
            result = args.out / f'{name}.result'
            try:
                with result.open('w') as f:
                    subprocess.run([args.fxc, f'{name}.list', *extra], cwd=args.out, stdout=f, stderr=subprocess.DEVNULL,
                                   timeout=limit or args.timeout)
            except subprocess.TimeoutExpired:
                return None
            for line in result.read_text(errors='replace').splitlines():
                parts = (line.split('\t') + ['', ''])[:3]
                if parts[0] == f'{name}.hlsl':
                    return ('OK', parts[2].strip()) if parts[1] == 'OK' else ('3-d3dcompile', parts[2].strip())
            return None

        def check(name, only=None):  # one process per shader: a slow or crashing one cannot take the others down
            (args.out / f'{name}.list').write_text(f'{name}.hlsl {"vs_3_0" if name.endswith("vert") else "ps_3_0"}\n')
            source_text = (args.out / f'{name}.hlsl').read_text(errors='replace')
            # Heavy shaders try the same order as light ones: the default optimizer first, then flow-control
            # preferences, then level 3, the unoptimized build, and finally the low optimization levels.
            # (The 4000/4400 builds can be numerically different from the default build, so only use
            # them when the earlier strategies fail; the older runtime compiled without a marker preferred
            # 0/400 in this order.) A heavy fragment shader that writes DEPTH keeps the previous order:
            # adding the depth output changes how the default optimizer handles the water shaders.
            # The exact flags that passed D3DCompile and Create*Shader are kept in the HLSL for the renderer.
            if only is not None:
                attempts = [(flags, 60) for flags in only]
            elif (args.out / f'{name}.hlsl').stat().st_size > 40000:
                if name.endswith('.frag') and 'float falconDepth : DEPTH;' in source_text:
                    attempts = [('4000', 30), ('4400', 30), ('8000', 60), ('0', 30), ('400', 20), ('4', 20)]
                else:
                    attempts = [('0', 30), ('400', 20), ('8000', 60), ('4', 20), ('4000', 25), ('4400', 25)]
            else:
                attempts = [('0', 15), ('400', 15), ('8000', 30), ('4000', 25), ('4400', 25), ('4', 20)]
            answer = None
            for flags, limit in attempts:
                got = run(name, [flags], min(limit, args.timeout))
                if got is None:
                    continue
                if got[0] == 'OK':
                    answer = got
                    break
                if answer is None:
                    answer = got
            if answer and answer[0] == 'OK':
                chosen = int(answer[1], 16)
                source = args.out / f'{name}.hlsl'
                text = source.read_text()
                if f'// falcon-flags ' in text:
                    text = '\n'.join(ln for ln in text.split('\n') if not ln.startswith('// falcon-flags '))
                if chosen != 0:
                    head, rest = text.split('\n', 1)
                    text = f'{head}\n// falcon-flags {chosen:x}\n{rest}'
                source.write_text(text)
                answer = ('OK', '' if chosen == 0 else f'flags {chosen:x}')
            return name, answer or ('3-d3dcompile', f'error: no result after {args.timeout} s')

        status.update(pool.map(check, todo))
        PS3_LIMITS = ('temp register', 'constant register', 'create refused', 'instruction slot')
        PRUNE_ORDER = (30, 16, 8, 12, 24, 10, 6, 4)
        LADDER_CONST = [(('pack',), 'pack')] + [
            (('pack', ('prune', t)), f'pack+prune{t}') for t in PRUNE_ORDER]
        LADDER_TEMP = [(('getters',), 'getters'), (('getters', 'pack'), 'getters+pack'), (('pack',), 'pack')] + [
            (('getters', 'pack', ('prune', t)), f'getters+pack+prune{t}') for t in PRUNE_ORDER] + [
            (('pack', ('prune', t)), f'pack+prune{t}') for t in PRUNE_ORDER]
        LADDER_OTHER = [(('guard',), 'guard')] + LADDER_CONST

        def tiers_for(error):
            msg = error.lower()
            if 'x4579' in msg:
                return [(('guard',), 'guard')] + LADDER_CONST
            if 'x4505' in msg or 'temp register' in msg:
                return LADDER_TEMP
            if 'x4507' in msg or 'constant register' in msg or 'create refused' in msg or 'instruction slot' in msg:
                return LADDER_CONST
            return LADDER_OTHER

        def try_tiers(program, cuts, error):
            """Retranslates with HLSL source transforms until one compiles (or every ladder step failed)."""
            seen = set()
            for xform, label in tiers_for(error):
                if xform in seen:
                    continue
                seen.add(xform)
                hlsl_errors, _ = translate(program, args.dump, args.out, False, cuts, xform)
                if hlsl_errors:
                    continue
                answer = check(f'{program}.frag', only=['0'])[1]
                if answer[0] == 'OK':
                    return answer, label
                if not any(k in answer[1].lower() for k in PS3_LIMITS) and 'x45' not in answer[1].lower():
                    break
            return None

        def reduce(program):
            """Gives up one effect after another until the pixel shader fits in the temporary registers."""
            frag, applied, names = (args.dump / f'{program}.frag').read_text(), [], []
            for label, functions in CUTS:
                if not cut(frag, functions)[1]:
                    continue
                applied.append(functions)
                names.append(label)
                translated, _ = translate(program, args.dump, args.out, False, applied)
                if translated:
                    break
                answer = check(f'{program}.frag')[1]
                status[f'{program}.frag'] = answer
                if answer[0] == 'OK':
                    status[f'{program}.vert'] = check(f'{program}.vert')[1]  # translated again: compile it again
                    return f'{program}: reduced to fit ps_3_0, without ' + ', '.join(names)
                if any(k in answer[1].lower() for k in PS3_LIMITS) or 'x45' in answer[1].lower():
                    got = try_tiers(program, applied, answer[1])
                    if got is not None:
                        status[f'{program}.frag'] = got[0]
                        status[f'{program}.vert'] = check(f'{program}.vert')[1]
                        return (f'{program}: reduced to fit ps_3_0, without ' + ', '.join(names) + ' (' + got[1] + ')')
                if not any(k in answer[1].lower() for k in PS3_LIMITS):
                    break
            return None

        too_big = [p for p in programs if any(k in status.get(f'{p}.frag', ('', ''))[1].lower() for k in PS3_LIMITS)]
        for line in pool.map(reduce, too_big):
            if line:
                notes.append(line)
                print(line)

        def finish(program):
            current = status.get(f'{program}.frag', ('3-d3dcompile', ''))[1]
            got = try_tiers(program, [], current)
            if got is None:
                return None
            status[f'{program}.frag'] = got[0]
            status[f'{program}.vert'] = check(f'{program}.vert')[1]
            return f'{program}: transformed to fit ps_3_0 ({got[1]})'

        remaining = [p for p in programs if status.get(f'{p}.frag', ('', ''))[0] != 'OK']
        for line in pool.map(finish, remaining):
            if line:
                notes.append(line)
                print(line)

    ok = lambda n: status[n][0] == 'OK'
    if args.cache:
        args.cache.mkdir(parents=True, exist_ok=True)
        for p in programs:
            if ok(p + '.vert') and ok(p + '.frag'):
                name = cache_name(read_source_raw(args.dump / f'{p}.vert'), read_source_raw(args.dump / f'{p}.frag'))
                for e in ('vert', 'frag'):
                    (args.cache / f'{name}.{e}.hlsl').write_text((args.out / f'{p}.{e}.hlsl').read_text())
    print(f'stages OK: {sum(map(ok, status))} / {len(status)}; complete programs: '
          f'{sum(ok(p + ".vert") and ok(p + ".frag") for p in programs)} / {len(programs)}')
    groups = collections.defaultdict(list)
    for n, (k, e) in sorted(status.items()):
        if k != 'OK':
            groups[(k, re.sub(r"'[^']*'", "'X'", re.sub(r'^.*?(?=error)', '', e))[:140])].append(n)
    for (k, e), names in sorted(groups.items(), key=lambda x: -len(x[1])):
        print(f'  {len(names)} {k} | {e} | {", ".join(names[:4])}')
    (args.out / 'status.txt').write_text(''.join(f'{n}\t{k}\t{e}\n' for n, (k, e) in sorted(status.items())))
    (args.out / 'notes.txt').write_text(''.join(n + '\n' for n in sorted(notes)))


if __name__ == '__main__':
    main()
