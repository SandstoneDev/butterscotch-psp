using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using UndertaleModLib;
using UndertaleModLib.Compiler;
using UndertaleModLib.Models;
using UndertaleModLib.Util;

if (args.Length != 3 && (args.Length != 5 || args[3] != "--empty-mask-allowlist"))
{
    Console.Error.WriteLine("Usage: MetroGmx GMX_PROJECT ATLAS_JSON OUTPUT_WIN [--empty-mask-allowlist JSON_FILE]");
    return 2;
}

var projectPath = Path.GetFullPath(args[0]);
var source = Path.GetDirectoryName(projectPath)!;
var project = XElement.Load(projectPath);
var atlasPath = Path.GetFullPath(args[1]);
var atlasDirectory = Path.GetDirectoryName(atlasPath)!;
var atlas = JsonSerializer.Deserialize<Atlas>(File.ReadAllText(atlasPath))!;
var data = UndertaleData.CreateNew();
var allowedEmptyMasks = args.Length == 5
    ? JsonSerializer.Deserialize<string[]>(File.ReadAllText(args[4]))!.ToHashSet(StringComparer.Ordinal)
    : new HashSet<string>(StringComparer.Ordinal);
var unsupportedMasks = new List<UnsupportedMask>();
data.GeneralInfo.Minor = 4;
data.GeneralInfo.Build = 1804;
data.GeneralInfo.BytecodeVersion = 16;
data.GeneralInfo.Name = data.Strings.MakeString("MetroB8");
data.GeneralInfo.DisplayName = data.Strings.MakeString("Butterscotch Metro");
data.GeneralInfo.GameID = 1;
data.GeneralInfo.Timestamp = 0;
data.GeneralInfo.DefaultWindowWidth = 480;
data.GeneralInfo.DefaultWindowHeight = 272;
data.Rooms.Clear();

IEnumerable<(string Name, string Path)> Resources(string tag)
{
    foreach (var node in project.Descendants(tag))
    {
        var relative = node.Value.Trim().Replace('\\', '/');
        if (!relative.Contains('/') || node.HasElements) continue;
        var name = Path.GetFileName(relative).Split('.')[0];
        var path = Path.Combine(source, relative);
        if (tag != "script") path += "." + tag + ".gmx";
        yield return (name, path);
    }
}

UndertaleString Str(string s) => data.Strings.MakeString(s);
static int Number(XElement element, string key, int fallback = 0) =>
    int.TryParse((string)element.Element(key), NumberStyles.Integer, CultureInfo.InvariantCulture, out var result)
        ? result : fallback;
static int IntAttr(XElement element, string key, int fallback = 0) =>
    int.TryParse((string)element.Attribute(key), NumberStyles.Integer, CultureInfo.InvariantCulture, out var result)
        ? result : fallback;
static uint Color(XElement element) => uint.TryParse((string)element.Attribute("colour"), out var result)
    ? result : 0xFFFFFFFF;
static float FloatAttr(XElement element, string key, float fallback) =>
    float.TryParse((string)element.Attribute(key), NumberStyles.Float, CultureInfo.InvariantCulture, out var result)
        ? result : fallback;

foreach (var name in atlas.Pages)
{
    var texture = new UndertaleEmbeddedTexture { Name = Str(name) };
    texture.TextureData.Image = GMImage.FromPng(File.ReadAllBytes(Path.Combine(atlasDirectory, name)));
    data.EmbeddedTextures.Add(texture);
}

UndertaleTexturePageItem PageItem(Region r, uint width, uint height)
{
    var page = new UndertaleTexturePageItem
    {
        TexturePage = data.EmbeddedTextures[r.Page],
        SourceX = r.X, SourceY = r.Y, SourceWidth = r.W, SourceHeight = r.H,
        TargetX = r.OffsetX, TargetY = r.OffsetY, TargetWidth = r.W, TargetHeight = r.H,
        BoundingWidth = checked((ushort)width), BoundingHeight = checked((ushort)height),
    };
    data.TexturePageItems.Add(page);
    return page;
}

var sprites = new Dictionary<string, UndertaleSprite>();
foreach (var (name, path) in Resources("sprite"))
{
    var xml = XElement.Load(path);
    var sprite = new UndertaleSprite
    {
        Name = Str(name), Width = (uint)Number(xml, "width"), Height = (uint)Number(xml, "height"),
        OriginX = Number(xml, "xorig"), OriginY = Number(xml, "yorigin"),
        MarginLeft = Number(xml, "bbox_left"), MarginRight = Number(xml, "bbox_right"),
        MarginTop = Number(xml, "bbox_top"), MarginBottom = Number(xml, "bbox_bottom"),
        BBoxMode = (uint)Number(xml, "bboxmode"), Transparent = true,
    };
    var sourceFrames = xml.Element("frames")?.Elements("frame").ToArray() ?? Array.Empty<XElement>();
    // The texture atlas is a rendering subset. Keep image_number/image_index
    // and mask_index semantics even for frames omitted from that subset.
    for (var i = 0; i < sourceFrames.Length; i++)
        if (IntAttr(sourceFrames[i], "index", -1) != i)
            throw new InvalidDataException($"{name}: source frame indices are not contiguous");
    if (atlas.Sprites.TryGetValue(name, out var frames))
    {
        if (frames.Length != sourceFrames.Length)
            throw new InvalidDataException($"{name}: atlas has {frames.Length} frames, source has {sourceFrames.Length}");
        foreach (var frame in frames)
        {
            sprite.Textures.Add(new UndertaleSprite.TextureEntry
            {
                Texture = PageItem(frame, sprite.Width, sprite.Height),
            });
        }
    }
    else
        foreach (var _ in sourceFrames) sprite.Textures.Add(new UndertaleSprite.TextureEntry());
    ImportMasks(sprite, xml, sourceFrames, Path.GetDirectoryName(path)!, allowedEmptyMasks, unsupportedMasks);
    sprites.Add(name, sprite);
    data.Sprites.Add(sprite);
}

static void ImportMasks(UndertaleSprite sprite, XElement xml, XElement[] frames, string directory,
    HashSet<string> allowedEmptyMasks, List<UnsupportedMask> unsupportedMasks)
{
    var name = sprite.Name.Content;
    var kind = Number(xml, "colkind");
    // GMX sepmasks is a per-frame boolean. The binary field with the same name
    // is the collision shape, while CollisionMasks.Count selects union/frame.
    sprite.SepMasks = kind switch
    {
        0 => UndertaleSprite.SepMaskType.Precise,
        1 => UndertaleSprite.SepMaskType.AxisAlignedRect,
        _ => throw new InvalidDataException($"{name}: unsupported GMX colkind {kind}; refusing an approximate collision mask"),
    };
    if (kind == 1 || frames.Length == 0) return;
    if (Number(xml, "type") != 0)
        throw new InvalidDataException($"{name}: precise masks require bitmap sprite type 0");
    var tolerance = Number(xml, "coltolerance");
    if (tolerance is < 0 or > 255 || sprite.BBoxMode > 2)
        throw new InvalidDataException($"{name}: unsupported mask tolerance/bboxmode");
    var width = checked((int)sprite.Width);
    var height = checked((int)sprite.Height);
    var stride = checked((width + 7) / 8);
    var separate = Number(xml, "sepmasks") != 0;
    var masks = new List<byte[]>();
    foreach (var frame in frames)
    {
        var relative = frame.Value.Replace('\\', Path.DirectorySeparatorChar).Replace('/', Path.DirectorySeparatorChar);
        var path = Path.Combine(directory, relative);
        var mask = separate || masks.Count == 0 ? new byte[checked(stride * height)] : masks[0];
        var key = $"{name}:{IntAttr(frame, "index", -1)}";
        byte[] png;
        try { png = File.ReadAllBytes(path); }
        catch (FileNotFoundException error)
        {
            throw new InvalidDataException($"{name}: missing/empty precise-mask source frame {path}", error);
        }
        if (png.Length == 0 && allowedEmptyMasks.Remove(key))
        {
            unsupportedMasks.Add(new UnsupportedMask(name, IntAttr(frame, "index"), path,
                "Zero-byte source PNG: unknown collision pixels; explicit empty placeholder, not an exact mask"));
            if (separate || masks.Count == 0) masks.Add(mask);
            continue;
        }
        if (png.Length == 0)
            throw new InvalidDataException($"{name}: missing/empty precise-mask source frame {path}");
        // Own/dispose the decoder explicitly; thousands of source frames must
        // not leave native ImageMagick images awaiting finalization.
        using var decoded = GMImage.FromPng(png).GetMagickImage();
        var image = GMImage.FromMagickImage(decoded);
        if (image.Width != width || image.Height != height)
            throw new InvalidDataException($"{name}: mask frame {frame.Value} is {image.Width}x{image.Height}, expected {width}x{height}");
        var pixels = image.GetRawImageData();
        for (var y = 0; y < height; y++)
        for (var x = 0; x < width; x++)
        {
            if (pixels[(y * width + x) * 4 + 3] <= tolerance) continue;
            if (sprite.BBoxMode == 2 && (x < sprite.MarginLeft || x > sprite.MarginRight ||
                y < sprite.MarginTop || y > sprite.MarginBottom)) continue;
            // GMS1 masks have full source dimensions, byte-padded rows, MSB first.
            mask[y * stride + x / 8] |= (byte)(0x80 >> (x & 7));
        }
        if (separate || masks.Count == 0) masks.Add(mask);
    }
    // GMX stores the editor's computed bounding box as well as its mode.
    // Preserve those original bounds, including for explicitly unsupported frames.
    foreach (var mask in masks)
        sprite.CollisionMasks.Add(new UndertaleSprite.MaskEntry(mask, width, height));
}

foreach (var (name, _) in Resources("sound")) data.Sounds.Add(new UndertaleSound { Name = Str(name) });
foreach (var (name, _) in Resources("font")) data.Fonts.Add(new UndertaleFont { Name = Str(name), DisplayName = Str(name) });

var backgrounds = new Dictionary<string, UndertaleBackground>();
foreach (var (name, _) in Resources("background"))
{
    var background = new UndertaleBackground { Name = Str(name), Transparent = true };
    backgrounds.Add(name, background);
    data.Backgrounds.Add(background);
}
foreach (var (name, region) in atlas.Tiles)
{
    var background = new UndertaleBackground
    {
        Name = Str(name), Transparent = true, Texture = PageItem(region, region.W, region.H),
    };
    backgrounds.Add(name, background);
    data.Backgrounds.Add(background);
}

var objectXml = Resources("object").ToDictionary(row => row.Name, row => XElement.Load(row.Path));
var objects = new Dictionary<string, UndertaleGameObject>();
foreach (var (name, xml) in objectXml)
{
    var obj = new UndertaleGameObject
    {
        Name = Str(name), Depth = Number(xml, "depth"), Solid = Number(xml, "solid") != 0,
        Visible = Number(xml, "visible") != 0, Persistent = Number(xml, "persistent") != 0,
        Sprite = sprites.GetValueOrDefault((string)xml.Element("spriteName") ?? ""),
        TextureMaskId = sprites.GetValueOrDefault((string)xml.Element("maskName") ?? ""),
    };
    objects.Add(name, obj);
    data.GameObjects.Add(obj);
}
foreach (var (name, xml) in objectXml)
    objects[name].ParentId = objects.GetValueOrDefault((string)xml.Element("parentName") ?? "");

var pending = new List<(UndertaleCode Code, string Gml)>();
UndertaleCode Code(string name, string gml)
{
    var code = new UndertaleCode { Name = Str(name) };
    data.Code.Add(code);
    pending.Add((code, ExplicitGlobals(gml)));
    return code;
}

// Underanalyzer expects explicit global members in legacy scripts that declare
// them using globalvar. Keep other members, comments and strings intact.
static string ExplicitGlobals(string gml)
{
    if (!gml.Contains("globalvar")) return gml;
    var declaration = new Regex(@"(?m)^\s*globalvar\s+([\w,\s]+);");
    var names = declaration.Matches(gml).SelectMany(match => match.Groups[1].Value
        .Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries)).ToHashSet();
    if (names.Count == 0) return gml;
    gml = declaration.Replace(gml, "\n");
    var tokens = new Regex("""//[^\r\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\.\s*\w+|\b[A-Za-z_]\w*\b""");
    return tokens.Replace(gml, match => names.Contains(match.Value) ? "global." + match.Value : match.Value);
}
foreach (var (name, path) in Resources("script"))
    data.Scripts.Add(new UndertaleScript { Name = Str(name), Code = Code("gml_Script_" + name, File.ReadAllText(path)) });

foreach (var (name, path) in Resources("room"))
{
    var room = new UndertaleRoom { Name = Str(name), Caption = Str(""), Flags = UndertaleRoom.RoomEntryFlags.ShowColor };
    data.Rooms.Add(room);
    if (name != "rmTrainstationDownstairs") continue;
    data.GeneralInfo.RoomOrder.Add(new UndertaleResourceById<UndertaleRoom, UndertaleChunkROOM> { Resource = room });
    var xml = XElement.Load(path);
    room.Width = (uint)Number(xml, "width");
    room.Height = (uint)Number(xml, "height");
    room.Speed = (uint)Number(xml, "speed");
    room.BackgroundColor = (uint)Number(xml, "colour");
    var instances = xml.Element("instances")!;
    if (Number(xml, "enableViews") != 0)
    {
        var view = xml.Element("views")!.Elements("view").First(item => IntAttr(item, "visible") != 0);
        var spawn = instances.Elements("instance").Single(item => (string)item.Attribute("objName") == "objPlayerMouse");
        var width = IntAttr(view, "wview");
        var height = IntAttr(view, "hview");
        room.Flags |= UndertaleRoom.RoomEntryFlags.EnableViews;
        room.Views[0] = new UndertaleRoom.View
        {
            Enabled = true,
            // The standalone build enters Metro directly at the player spawn.
            ViewX = IntAttr(spawn, "x") - width / 2, ViewY = IntAttr(spawn, "y") - height / 2,
            ViewWidth = width, ViewHeight = height,
            PortX = IntAttr(view, "xport"), PortY = IntAttr(view, "yport"),
            PortWidth = IntAttr(view, "wport"), PortHeight = IntAttr(view, "hport"),
            BorderX = (uint)IntAttr(view, "hborder"), BorderY = (uint)IntAttr(view, "vborder"),
            SpeedX = IntAttr(view, "hspeed"), SpeedY = IntAttr(view, "vspeed"),
        };
    }
    var roomCode = (string)xml.Element("code") ?? "";
    if (roomCode.Trim().Length != 0) room.CreationCodeId = Code("gml_RoomCC_" + name + "_Create", roomCode);
    foreach (var item in instances.Elements("instance"))
    {
        var id = ++data.GeneralInfo.LastObj;
        var obj = new UndertaleRoom.GameObject
        {
            InstanceID = id, X = IntAttr(item, "x"), Y = IntAttr(item, "y"), Color = Color(item),
            ScaleX = FloatAttr(item, "scaleX", 1), ScaleY = FloatAttr(item, "scaleY", 1),
            Rotation = FloatAttr(item, "rotation", 0), ObjectDefinition = objects[(string)item.Attribute("objName")!],
        };
        var gml = (string)item.Attribute("code") ?? "";
        if (gml.Trim().Length != 0) obj.CreationCode = Code($"gml_RoomCC_{name}_{id}_Create", gml);
        room.GameObjects.Add(obj);
    }
    foreach (var item in xml.Element("tiles")!.Elements("tile"))
    {
        var w = IntAttr(item, "w");
        var h = IntAttr(item, "h");
        var key = $"{(string)item.Attribute("bgName")}_{IntAttr(item, "xo")}_{IntAttr(item, "yo")}_{w}_{h}";
        room.Tiles.Add(new UndertaleRoom.Tile
        {
            X = IntAttr(item, "x"), Y = IntAttr(item, "y"), Width = (uint)w, Height = (uint)h,
            BackgroundDefinition = backgrounds[key], Color = Color(item),
            InstanceID = ++data.GeneralInfo.LastTile, TileDepth = IntAttr(item, "depth"),
            ScaleX = FloatAttr(item, "scaleX", 1), ScaleY = FloatAttr(item, "scaleY", 1),
        });
    }
}
if (data.GeneralInfo.RoomOrder.Count != 1) throw new InvalidDataException("Missing Metro room");

static string EventCode(XElement e)
{
    var lines = new List<string>();
    foreach (var action in e.Elements("action"))
    {
        var kind = (string)action.Element("functionname") ?? "";
        var arguments = action.Element("arguments")!.Elements("argument").ToArray();
        switch (kind)
        {
            case "":
                lines.Add((string)arguments[0].Element("string") ?? "");
                break;
            case "action_execute_script":
                lines.Add($"{arguments[0].Element("script")!.Value}({string.Join(",", arguments.Skip(1).Select(a => a.Element("string")!.Value))});");
                break;
            case "action_if_variable":
                var op = arguments[2].Element("string")!.Value switch { "0" => "==", "1" => "<", "2" => ">", _ => throw new InvalidDataException("Unknown comparison") };
                lines.Add($"if ({arguments[0].Element("string")!.Value} {op} {arguments[1].Element("string")!.Value})");
                break;
            default:
                throw new InvalidDataException($"Unknown action {kind}");
        }
    }
    return string.Join("\n", lines);
}

foreach (var (name, xml) in objectXml)
{
    foreach (var e in xml.Element("events")!.Elements("event"))
    {
        var type = (EventType)IntAttr(e, "eventtype");
        var target = (string)e.Attribute("ename");
        var subtype = target == null ? IntAttr(e, "enumb") : data.GameObjects.IndexOf(objects[target]);
        var gml = EventCode(e);
        if (gml.Trim().Length == 0) continue;
        var code = Code($"gml_Object_{name}_{type}_{subtype}", gml);
        CodeImportGroup.LinkEvent(objects[name], code, type, (uint)subtype);
    }
}

var compiler = new CodeImportGroup(data) { AutoCreateAssets = false };
if (allowedEmptyMasks.Count != 0)
    throw new InvalidDataException($"Unused empty-mask allowlist entries: {string.Join(", ", allowedEmptyMasks)}");
foreach (var (code, gml) in pending) compiler.QueueReplace(code, gml);
Console.WriteLine($"Compiling {pending.Count} code entries, {data.GameObjects.Count} objects, {data.EmbeddedTextures.Count} texture pages");
compiler.Import();
using (var file = File.Create(args[2])) UndertaleIO.Write(file, data);
File.WriteAllText(args[2] + ".masks.json", JsonSerializer.Serialize(new
{
    Sprites = data.Sprites.Count,
    Frames = data.Sprites.Sum(s => s.Textures.Count),
    Masks = data.Sprites.Sum(s => s.CollisionMasks.Count),
    PackedBytes = data.Sprites.Sum(s => s.CollisionMasks.Sum(m => m.Data.Length)),
    UnsupportedFrames = unsupportedMasks,
}, new JsonSerializerOptions { WriteIndented = true }));
return 0;

record UnsupportedMask(string Sprite, int Frame, string Source, string Reason);
record Region(int Page, ushort X, ushort Y, ushort W, ushort H, ushort OffsetX, ushort OffsetY);
record Atlas(string[] Pages, Dictionary<string, Region[]> Sprites, Dictionary<string, Region> Tiles);
