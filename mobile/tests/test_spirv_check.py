#!/usr/bin/env python3
"""Integration tests: compile real GLSL and run the offline checker."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

MOBILE = Path(__file__).resolve().parents[1]
CHECK = MOBILE / 'tools' / 'check_spirv.py'


class ShaderChecks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='mobile-spirv-check-')
        cls.root = Path(cls.temp.name)
        cls.index = 0

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def compile(self, source, stage='comp', target='vulkan1.1'):
        type(self).index += 1
        path = self.root / f'{self.index}.{stage}'
        path.write_text('#version 450\n' + source)
        binary = path.with_suffix('.spv')
        proc = subprocess.run(['glslangValidator', '-V', '--target-env', target, str(path), '-o', str(binary)], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        return binary

    def expect(self, binary, ok, *options, contains=None):
        p = subprocess.run([sys.executable, '-B', str(CHECK), str(binary), *options], capture_output=True, text=True)
        self.assertEqual(p.returncode == 0, ok, p.stdout + p.stderr)
        if contains:
            self.assertIn(contains, p.stdout + p.stderr)

    def test_existing_shaders(self):
        files = [('visualizer/shaders/fullscreen.vert', 'vert', '4'),
                 ('visualizer/shaders/scene.frag', 'frag', '4'),
                 ('visualizer/shaders/composite.frag', 'frag', '4'),
                 ('tests/compute_indirect.comp', 'comp', '4'),
                 ('tests/async_frame_images.comp', 'comp', '4'),
                 ('tests/attachment_input.frag', 'frag', '6')]
        for filename, stage, sets in files:
            with self.subTest(filename=filename):
                binary = self.compile((MOBILE / filename).read_text().replace('#version 450\n', '', 1), stage)
                self.expect(binary, True, '--stage', stage, '--max-bound-sets', sets)

    def test_descriptor_bindings_and_categories(self):
        cases = [
            ('layout(set=3,binding=1) buffer B {float x;} b; void main(){b.x=1;}', 'binding 1'),
            ('layout(set=2,binding=0) buffer B {float x;} b; void main(){b.x=1;}', 'incompatible'),
            ('layout(set=0,binding=0) uniform sampler2D s; layout(set=3,binding=0) buffer B {float x;} b; void main(){b.x=texture(s,vec2(0)).x;}', 'textures'),
        ]
        for body, text in cases:
            with self.subTest(body=body):
                binary = self.compile('layout(local_size_x=1) in;\n' + body)
                self.expect(binary, False, '--stage', 'comp', contains=text)
        body = '''layout(local_size_x=1) in;
layout(set=0,binding=0) uniform textureBuffer s;
layout(set=1,binding=0) uniform sampler sm;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=texelFetch(samplerBuffer(s, sm),0).x;}'''
        self.expect(self.compile(body), False, '--stage', 'comp', contains='SampledBuffer')

    def test_set_limit_and_input_attachment(self):
        source = (MOBILE / 'tests/attachment_input.frag').read_text().replace('#version 450\n', '', 1)
        b = self.compile(source, 'frag')
        self.expect(b, False, '--stage', 'frag', contains='set 5 unavailable')
        self.expect(b, True, '--stage', 'frag', '--max-bound-sets', '6')
        self.expect(b, False, '--stage', 'comp')
        self.expect(b, False, '--stage', 'frag', '--entry', 'missing')

    def test_push_range_and_layout(self):
        def make(offset, ty='vec4'):
            return self.compile(f'''layout(local_size_x=1) in;
layout(push_constant) uniform P {{layout(offset={offset}) {ty} x;}} p;
layout(set=3,binding=0) buffer B {{float x;}} b;
void main(){{b.x=p.x.x;}}''')
        self.expect(make(112), True, '--stage', 'comp')
        self.expect(make(120, 'vec2'), True, '--stage', 'comp')
        self.expect(make(128, 'vec2'), False, '--stage', 'comp', contains='exceeds 128')
        array = self.compile('''layout(local_size_x=1) in;
layout(push_constant) uniform P {layout(offset=64) float a[2][8];} p;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=p.a[1][7];}''')
        self.expect(array, True, '--stage', 'comp')
        matrix = self.compile('''layout(local_size_x=1) in;
layout(push_constant) uniform P {layout(row_major,offset=112) mat2x3 m;} p;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=p.m[0][0];}''')
        self.expect(matrix, False, '--stage', 'comp', contains='exceeds 128')

    def test_descriptor_array_mode_and_capacity(self):
        b = self.compile('''layout(local_size_x=1) in;
layout(set=0,binding=0) uniform texture2D tex[4];
layout(set=1,binding=0) uniform sampler sm;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=texture(sampler2D(tex[2],sm),vec2(0)).x;}''', target='vulkan1.2')
        self.expect(b, False, '--stage', 'comp', '--target', 'vulkan1.2', contains='require bindless')
        self.expect(b, False, '--stage', 'comp', '--target', 'vulkan1.2', '--bindless-capacities', '2', '2', '2', contains='exceeds')
        self.expect(b, True, '--stage', 'comp', '--target', 'vulkan1.2', '--bindless-capacities', '4', '2', '2')
        self.expect(b, False, '--stage', 'comp', '--target', 'vulkan1.1', contains='spirv-val')

    def test_runtime_descriptor_array_capability_gate(self):
        b = self.compile('''#extension GL_EXT_nonuniform_qualifier : require
layout(local_size_x=1) in;
layout(set=0,binding=0) uniform texture2D tex[];
layout(set=1,binding=0) uniform sampler sm;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=texture(sampler2D(tex[nonuniformEXT(gl_GlobalInvocationID.x)],sm),vec2(0)).x;}''', target='vulkan1.2')
        flags = ('--stage', 'comp', '--target', 'vulkan1.2', '--bindless-capacities', '64', '32', '32')
        self.expect(b, False, *flags, contains='RuntimeDescriptorArray')
        self.expect(b, True, *flags, '--allow-capability', 'ShaderNonUniform',
                    '--allow-capability', 'RuntimeDescriptorArray',
                    '--allow-capability', 'SampledImageArrayNonUniformIndexing')
        self.expect(b, False, '--stage', 'comp', '--target', 'vulkan1.2',
                    '--allow-capability', 'RuntimeDescriptorArray', contains='require --bindless-capacities')

    def test_decoration_group_rejected_by_backend(self):
        binary = self.compile('''layout(local_size_x=1) in;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=1;}''')
        dis = subprocess.run(['spirv-dis', str(binary)], check=True, capture_output=True, text=True).stdout
        needle = '               OpDecorate %b DescriptorSet 3'
        self.assertEqual(dis.count(needle), 1)
        dis = dis.replace(needle, '       %group = OpDecorationGroup\n'
                          '               OpDecorate %group DescriptorSet 3\n'
                          '               OpGroupDecorate %group %b')
        asm = self.root / 'group.spvasm'; asm.write_text(dis)
        grouped = self.root / 'group.spv'
        subprocess.run(['spirv-as', '--target-env', 'vulkan1.1', str(asm), '-o', str(grouped)], check=True, capture_output=True)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(grouped)], check=True, capture_output=True)
        self.expect(grouped, False, '--stage', 'comp', contains='decoration groups')

    def test_capability_opt_in_and_invalid_binary(self):
        b = self.compile('''#extension GL_ARB_gpu_shader_int64 : require
layout(local_size_x=1) in;
layout(set=3,binding=0) buffer B {uint64_t x;} b;
void main(){b.x=uint64_t(1);}''')
        self.expect(b, False, '--stage', 'comp', contains='Int64')
        self.expect(b, True, '--stage', 'comp', '--allow-capability', 'Int64')
        broken = self.root / 'broken.spv'; broken.write_bytes(b'bad')
        self.expect(broken, False, '--stage', 'comp', contains='spirv-val')


if __name__ == '__main__':
    unittest.main()
