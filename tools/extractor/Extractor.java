// Dumps block/item behaviour data that the vanilla --reports generator doesn't cover.
// (Item components such as max stack size come from the --reports components report instead.)
// Compiled and run against the official server jar by tools/refresh_data.py:
//
//   javac -cp <server jar + libraries> -d out Extractor.java
//   java  -cp out:<server jar + libraries> Extractor data/extracted.json
//
// Only facts about the game (ids, flags, numbers) are written; no Mojang code or assets.
import com.google.gson.GsonBuilder;
import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import java.io.FileWriter;
import java.lang.reflect.Field;
import net.minecraft.SharedConstants;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.StandingAndWallBlockItem;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.EntityBlock;
import net.minecraft.world.phys.AABB;
import net.minecraft.world.level.block.SoundType;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.Fluids;

public class Extractor {
    static int offGridFaces = 0;
    // Binds the block tags recorded from the vanilla server (vanilla_config.json, ids expanded):
    // some behaviour reads them (fluids: minecraft:washed_away_by_fluids, blocks_fluid_flow).
    static void bindBlockTags(String vanillaConfig) throws Exception {
        var root = com.google.gson.JsonParser.parseReader(new java.io.FileReader(vanillaConfig)).getAsJsonObject();
        var tags = root.getAsJsonObject("tags").getAsJsonObject("minecraft:block");
        java.util.Map<Integer, java.util.List<net.minecraft.tags.TagKey<Block>>> byBlock = new java.util.HashMap<>();
        for (var e : tags.entrySet()) {
            var key = net.minecraft.tags.TagKey.create(net.minecraft.core.registries.Registries.BLOCK, net.minecraft.resources.Identifier.parse(e.getKey()));
            for (var id : e.getValue().getAsJsonArray()) byBlock.computeIfAbsent(id.getAsInt(), k -> new java.util.ArrayList<>()).add(key);
        }
        var bind = net.minecraft.core.Holder.Reference.class.getDeclaredMethod("bindTags", java.util.Collection.class);
        bind.setAccessible(true);
        for (Block b : BuiltInRegistries.BLOCK)
            bind.invoke(BuiltInRegistries.BLOCK.wrapAsHolder(b), byBlock.getOrDefault(BuiltInRegistries.BLOCK.getId(b), java.util.List.of()));
    }
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        bindBlockTags(args[1]);
        JsonObject root = new JsonObject();
        EmptyBlockGetter level = EmptyBlockGetter.INSTANCE;
        BlockPos pos = BlockPos.ZERO;
        var lookup = net.minecraft.data.registries.VanillaRegistries.createWorldLookup();

        // Per block state, indexed by the global state id (Block.BLOCK_STATE_REGISTRY).
        JsonArray states = new JsonArray(), states2 = new JsonArray();
        JsonArray shapes = new JsonArray();
        JsonArray stateShapes = new JsonArray();
        java.util.Map<String, Integer> shapeIndex = new java.util.HashMap<>();
        JsonArray faceMasks = new JsonArray();
        JsonArray stateFaces = new JsonArray();
        JsonArray stateFluids = new JsonArray();
        JsonArray outlineShapes = new JsonArray(), stateOutline = new JsonArray();
        java.util.Map<String, Integer> outlineIndex = new java.util.HashMap<>();
        java.util.Map<String, Integer> faceIndex = new java.util.HashMap<>();
        net.minecraft.world.level.material.Fluid[] fluidTypes = {Fluids.FLOWING_WATER, Fluids.WATER, Fluids.FLOWING_LAVA, Fluids.LAVA};
        Class<?> FF = net.minecraft.world.level.material.FlowingFluid.class;
        Class<?> BG = net.minecraft.world.level.BlockGetter.class, FL = net.minecraft.world.level.material.Fluid.class;
        var canHoldAnyFluid = FF.getDeclaredMethod("canHoldAnyFluid", BlockState.class);
        var canHoldFluid = FF.getDeclaredMethod("canHoldFluid", BG, BlockPos.class, BlockState.class, FL);
        var canHoldSpecificFluid = FF.getDeclaredMethod("canHoldSpecificFluid", BG, BlockPos.class, BlockState.class, FL);
        for (var m : new java.lang.reflect.Method[]{canHoldAnyFluid, canHoldFluid, canHoldSpecificFluid}) m.setAccessible(true);
        java.util.List<BlockState> shapeReps = new java.util.ArrayList<>();
        for (BlockState state : Block.BLOCK_STATE_REGISTRY) {
            int flags = 0;
            if (state.isAir()) flags |= 1;
            if (state.canBeReplaced()) flags |= 1 << 1;
            var collision = state.getCollisionShape(level, pos);
            if (!collision.isEmpty()) flags |= 1 << 2;
            if (Block.isShapeFullBlock(collision)) flags |= 1 << 3;
            if (state.isRandomlyTicking()) flags |= 1 << 4;
            var fluid = state.getFluidState();
            if (fluid.is(Fluids.WATER) || fluid.is(Fluids.FLOWING_WATER)) flags |= 1 << 5;
            if (fluid.is(Fluids.LAVA) || fluid.is(Fluids.FLOWING_LAVA)) flags |= 1 << 6;
            for (Direction d : Direction.values())
                if (state.isFaceSturdy(level, pos, d)) flags |= 1 << (7 + d.get3DDataValue());
            if (state.isSolid()) flags |= 1 << 13;
            if (state.canOcclude()) flags |= 1 << 14;
            if (fluid.isSource()) flags |= 1 << 15;
            flags |= (state.getLightEmission() & 15) << 16;
            flags |= (state.getLightDampening() & 15) << 20;
            if (state.requiresCorrectToolForDrops()) flags |= 1 << 24;
            // SupportType.CENTER on the top and bottom faces (Block.canSupportCenter).
            if (state.isFaceSturdy(level, pos, Direction.UP, net.minecraft.world.level.block.SupportType.CENTER)) flags |= 1 << 25;
            if (state.isFaceSturdy(level, pos, Direction.DOWN, net.minecraft.world.level.block.SupportType.CENTER)) flags |= 1 << 26;
            if (state.isFaceSturdy(level, pos, Direction.UP, net.minecraft.world.level.block.SupportType.RIGID)) flags |= 1 << 27; // canSupportRigidBlock
            if (state.isSignalSource()) flags |= 1 << 28;
            if (state.isRedstoneConductor(level, pos)) flags |= 1 << 29;
            if (state.useShapeForLightOcclusion()) flags |= 1 << 30;
            if (fluid.isRandomlyTicking()) flags |= 1 << 31;
            states.add(flags);
            int flags2 = 0; // the second set (state_flags2)
            if (state.isSuffocating(level, pos)) flags2 |= 1;
            states2.add(flags2);
            // The state's fluid and how fluids treat the block (FlowingFluid, BucketItem), see
            // FluidInfo in fluids.hpp: type (minecraft:fluid id), amount, falling, blocksMotion,
            // collision shape is Shapes.block(), LiquidBlockContainer, BucketPickup,
            // canPlaceLiquid and canBeReplaced per fluid, SimpleWaterloggedBlock.
            int fl = BuiltInRegistries.FLUID.getId(fluid.getType()) | fluid.getAmount() << 3;
            if (!fluid.isEmpty() && fluid.getValue(net.minecraft.world.level.material.FlowingFluid.FALLING)) fl |= 1 << 7;
            if ((boolean) canHoldAnyFluid.invoke(null, state)) fl |= 1 << 8;
            if (collision == net.minecraft.world.phys.shapes.Shapes.block()) fl |= 1 << 9;
            Block blk = state.getBlock();
            if (blk instanceof net.minecraft.world.level.block.LiquidBlockContainer) fl |= 1 << 10;
            if (blk instanceof net.minecraft.world.level.block.BucketPickup) fl |= 1 << 11;
            for (int i = 0; i < 4; i++) {
                if (blk instanceof net.minecraft.world.level.block.LiquidBlockContainer c && c.canPlaceLiquid(null, level, pos, state, fluidTypes[i])) fl |= 1 << (12 + i);
                if (state.canBeReplaced(fluidTypes[i])) fl |= 1 << (16 + i);
                if ((boolean) canHoldFluid.invoke(null, level, pos, state, fluidTypes[i])) fl |= 1 << (21 + i);
                if ((boolean) canHoldSpecificFluid.invoke(null, level, pos, state, fluidTypes[i])) fl |= 1 << (25 + i);
            }
            if (blk instanceof net.minecraft.world.level.block.SimpleWaterloggedBlock) fl |= 1 << 20;
            stateFluids.add(fl);
            // Light occlusion faces (LightEngine.getOcclusionShape) as 16x16 masks, for states whose
            // shape matters (canOcclude and useShapeForLightOcclusion); deduplicated like shapes.
            int faceIdx = -1;
            if (state.canOcclude() && state.useShapeForLightOcclusion()) {
                JsonArray faces = new JsonArray();
                for (Direction d : Direction.values()) {
                    long[] mask = new long[4];
                    for (AABB b : state.getFaceOcclusionShape(d).toAabbs()) {
                        double[] u, v;
                        switch (d.getAxis()) {
                            case Y -> { u = new double[]{b.minX, b.maxX}; v = new double[]{b.minZ, b.maxZ}; }
                            case X -> { u = new double[]{b.minY, b.maxY}; v = new double[]{b.minZ, b.maxZ}; }
                            default -> { u = new double[]{b.minX, b.maxX}; v = new double[]{b.minY, b.maxY}; }
                        }
                        for (double c : new double[]{u[0], u[1], v[0], v[1]})
                            if (Math.abs(c * 16 - Math.rint(c * 16)) > 1e-9) offGridFaces++;
                        for (int j = 0; j < 16; j++)
                            for (int i = 0; i < 16; i++) {
                                double cu = (i + 0.5) / 16, cv = (j + 0.5) / 16;
                                if (cu > u[0] && cu < u[1] && cv > v[0] && cv < v[1]) mask[(i + j * 16) >> 6] |= 1L << ((i + j * 16) & 63);
                            }
                    }
                    for (long m : mask) faces.add(Long.toUnsignedString(m));
                }
                String fkey = faces.toString();
                Integer fi = faceIndex.get(fkey);
                if (fi == null) {
                    fi = faceMasks.size();
                    faceIndex.put(fkey, fi);
                    faceMasks.add(faces);
                }
                faceIdx = fi;
            }
            stateFaces.add(faceIdx);
            // Collision boxes, deduplicated into a shape table.
            JsonArray boxes = new JsonArray();
            for (AABB b : collision.toAabbs()) {
                JsonArray box = new JsonArray();
                box.add(b.minX); box.add(b.minY); box.add(b.minZ); box.add(b.maxX); box.add(b.maxY); box.add(b.maxZ);
                boxes.add(box);
            }
            String key = boxes.toString();
            Integer idx = shapeIndex.get(key);
            if (idx == null) {
                idx = shapes.size();
                shapeIndex.put(key, idx);
                shapes.add(boxes);
            }
            stateShapes.add(idx);
            if (idx == shapeReps.size()) shapeReps.add(state);
            // Outline shapes (BlockState.getShape, empty context: what ClipContext.Block.OUTLINE hits).
            JsonArray outline = new JsonArray();
            for (AABB b : state.getShape(level, pos).toAabbs()) {
                JsonArray box = new JsonArray();
                box.add(b.minX); box.add(b.minY); box.add(b.minZ); box.add(b.maxX); box.add(b.maxY); box.add(b.maxZ);
                outline.add(box);
            }
            Integer oi = outlineIndex.get(outline.toString());
            if (oi == null) {
                oi = outlineShapes.size();
                outlineIndex.put(outline.toString(), oi);
                outlineShapes.add(outline);
            }
            stateOutline.add(oi);
        }
        // Shapes.mergedFaceOccludes for every pair of collision shapes (a * count + b), a bit per
        // Direction (3D data value): what FlowingFluid.canPassThroughWall decides with.
        JsonArray faceOccludes = new JsonArray();
        for (BlockState a : shapeReps)
            for (BlockState b : shapeReps) {
                int mask = 0;
                for (Direction d : Direction.values())
                    if (net.minecraft.world.phys.shapes.Shapes.mergedFaceOccludes(a.getCollisionShape(level, pos), b.getCollisionShape(level, pos), d))
                        mask |= 1 << d.get3DDataValue();
                faceOccludes.add(mask);
            }
        root.add("shape_face_occludes", faceOccludes);
        // Check canPassThroughWall against the way fluids.cpp rebuilds it from the table.
        var canPassThroughWall = net.minecraft.world.level.material.FlowingFluid.class.getDeclaredMethod("canPassThroughWall",
            Direction.class, net.minecraft.world.level.BlockGetter.class, BlockPos.class, BlockState.class, BlockPos.class, BlockState.class);
        canPassThroughWall.setAccessible(true);
        java.util.List<BlockState> allStates = new java.util.ArrayList<>();
        Block.BLOCK_STATE_REGISTRY.forEach(allStates::add);
        java.util.Random random = new java.util.Random(1);
        int wallMismatches = 0;
        for (int i = 0; i < 400000; i++) {
            BlockState a = i < 200000 ? shapeReps.get(random.nextInt(shapeReps.size())) : allStates.get(random.nextInt(allStates.size()));
            BlockState b = i < 200000 ? shapeReps.get(random.nextInt(shapeReps.size())) : allStates.get(random.nextInt(allStates.size()));
            Direction d = Direction.values()[random.nextInt(6)];
            boolean vanilla = (boolean) canPassThroughWall.invoke(null, d, level, pos, a, pos.relative(d), b);
            var sa = a.getCollisionShape(level, pos);
            var sb = b.getCollisionShape(level, pos);
            boolean ours = sb != net.minecraft.world.phys.shapes.Shapes.block() && sa != net.minecraft.world.phys.shapes.Shapes.block()
                && ((sa.isEmpty() && sb.isEmpty()) || !net.minecraft.world.phys.shapes.Shapes.mergedFaceOccludes(sa, sb, d));
            if (vanilla != ours) wallMismatches++;
        }
        if (wallMismatches > 0) System.err.println("WARNING: canPassThroughWall differs from fluids.cpp's rebuild in " + wallMismatches + " samples");
        // And how fluids.cpp combines the recorded predicates (FlowingFluid.canMaybePassThrough,
        // canPassThrough, isWaterHole), for water and lava.
        var canMaybePassThrough = FF.getDeclaredMethod("canMaybePassThrough", BG, BlockPos.class, BlockState.class, Direction.class, BlockPos.class, BlockState.class,
            net.minecraft.world.level.material.FluidState.class);
        var canPassThrough = FF.getDeclaredMethod("canPassThrough", BG, FL, BlockPos.class, BlockState.class, Direction.class, BlockPos.class, BlockState.class,
            net.minecraft.world.level.material.FluidState.class);
        var isWaterHole = FF.getDeclaredMethod("isWaterHole", BG, BlockPos.class, BlockState.class, BlockPos.class, BlockState.class);
        for (var m : new java.lang.reflect.Method[]{canMaybePassThrough, canPassThrough, isWaterHole}) m.setAccessible(true);
        int ruleMismatches = 0;
        for (int i = 0; i < 400000; i++) {
            BlockState a = allStates.get(random.nextInt(allStates.size())), b = allStates.get(random.nextInt(allStates.size()));
            if (i % 2 == 0) a = random.nextBoolean() ? net.minecraft.world.level.block.Blocks.WATER.defaultBlockState() : net.minecraft.world.level.block.Blocks.LAVA.defaultBlockState();
            Direction d = Direction.values()[random.nextInt(6)];
            var self = (net.minecraft.world.level.material.FlowingFluid) (random.nextBoolean() ? Fluids.WATER : Fluids.LAVA);
            var flowing = self.getFlowing();
            boolean wall = (boolean) canPassThroughWall.invoke(null, d, level, pos, a, pos.relative(d), b);
            var bf = b.getFluidState();
            boolean sourceOfThis = bf.getType().isSame(self) && bf.isSource();
            boolean maybe = !sourceOfThis && (boolean) canHoldAnyFluid.invoke(null, b) && wall;
            if (maybe != (boolean) canMaybePassThrough.invoke(self, level, pos, a, d, pos.relative(d), b, bf)) ruleMismatches++;
            boolean passOurs = maybe && (boolean) canHoldSpecificFluid.invoke(null, level, pos.relative(d), b, flowing);
            if (passOurs != (boolean) canPassThrough.invoke(self, level, flowing, pos, a, d, pos.relative(d), b, bf)) ruleMismatches++;
            boolean downWall = (boolean) canPassThroughWall.invoke(null, Direction.DOWN, level, pos, a, pos.below(), b);
            boolean holeOurs = downWall && (bf.getType().isSame(self) || (boolean) canHoldFluid.invoke(null, level, pos.below(), b, flowing));
            if (holeOurs != (boolean) isWaterHole.invoke(self, level, pos, a, pos.below(), b)) ruleMismatches++;
        }
        if (ruleMismatches > 0) System.err.println("WARNING: fluid pass-through rules differ from fluids.cpp's rebuild in " + ruleMismatches + " samples");
        root.add("state_flags", states);
        root.add("state_flags2", states2);
        root.add("shapes", shapes);
        root.add("state_shape", stateShapes);
        root.add("face_masks", faceMasks);
        root.add("state_faces", stateFaces);
        root.add("state_fluid", stateFluids);
        root.add("outline_shapes", outlineShapes);
        root.add("state_outline", stateOutline);
        if (offGridFaces > 0) System.err.println("WARNING: " + offGridFaces + " light face coordinates off the 1/16 grid");

        JsonObject blocks = new JsonObject();
        for (Block block : BuiltInRegistries.BLOCK) {
            JsonObject b = new JsonObject();
            JsonArray classes = new JsonArray();
            for (Class<?> c = block.getClass(); c != null && c != Object.class; c = c.getSuperclass()) classes.add(c.getSimpleName());
            b.add("classes", classes);
            b.addProperty("hardness", block.defaultDestroyTime());
            SoundType sound = block.defaultBlockState().getSoundType();
            JsonObject s = new JsonObject();
            s.addProperty("place", BuiltInRegistries.SOUND_EVENT.getKey(sound.getPlaceSound()).toString());
            s.addProperty("break", BuiltInRegistries.SOUND_EVENT.getKey(sound.getBreakSound()).toString());
            s.addProperty("volume", sound.getVolume());
            s.addProperty("pitch", sound.getPitch());
            s.addProperty("fall", BuiltInRegistries.SOUND_EVENT.getKey(sound.getFallSound()).toString());
            s.addProperty("step", BuiltInRegistries.SOUND_EVENT.getKey(sound.getStepSound()).toString());
            b.add("sound", s);
            Item item = block.asItem();
            b.addProperty("item", BuiltInRegistries.ITEM.getKey(item).toString());
            b.addProperty("friction", block.getFriction());
            if (block.getFallDistanceReduction() != 0.0F) b.addProperty("fall_distance_reduction", block.getFallDistanceReduction());
            if (block.getSpeedFactor() != 1.0F) b.addProperty("speed_factor", block.getSpeedFactor());
            if (block.getJumpFactor() != 1.0F) b.addProperty("jump_factor", block.getJumpFactor());
            if (block.getBounceRestitution() != 0.0F) b.addProperty("bounce_restitution", block.getBounceRestitution());
            block.getLootTable().ifPresent(key -> b.addProperty("loot_table", key.identifier().toString()));
            b.addProperty("instrument", block.defaultBlockState().instrument().getSerializedName());
            // Open/close (or click on/off) sounds from the block's BlockSetType / WoodType.
            for (Class<?> c = block.getClass(); c != null && c != Object.class; c = c.getSuperclass()) {
                for (Field f : c.getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                    f.setAccessible(true);
                    Object v = f.get(block);
                    net.minecraft.sounds.SoundEvent open = null, close = null;
                    if (v instanceof net.minecraft.world.level.block.state.properties.BlockSetType t) {
                        if (block instanceof net.minecraft.world.level.block.DoorBlock) { open = t.doorOpen(); close = t.doorClose(); }
                        else if (block instanceof net.minecraft.world.level.block.TrapDoorBlock) { open = t.trapdoorOpen(); close = t.trapdoorClose(); }
                        else if (block instanceof net.minecraft.world.level.block.ButtonBlock) { open = t.buttonClickOn(); close = t.buttonClickOff(); }
                        else { open = t.pressurePlateClickOn(); close = t.pressurePlateClickOff(); }
                    } else if (v instanceof net.minecraft.world.level.block.state.properties.WoodType w && block instanceof net.minecraft.world.level.block.FenceGateBlock) {
                        open = w.fenceGateOpen(); close = w.fenceGateClose();
                    } else if (c == net.minecraft.world.level.block.ChestBlock.class && f.getName().equals("openSound")) { // chest lids
                        Field cf = c.getDeclaredField("closeSound");
                        cf.setAccessible(true);
                        open = (net.minecraft.sounds.SoundEvent) v;
                        close = (net.minecraft.sounds.SoundEvent) cf.get(block);
                    }
                    if (open != null) {
                        b.addProperty("open_sound", BuiltInRegistries.SOUND_EVENT.getKey(open).toString());
                        b.addProperty("close_sound", BuiltInRegistries.SOUND_EVENT.getKey(close).toString());
                    }
                }
            }
            // FireBlock.setFlammable: ignite and burn odds (0 if the block doesn't burn).
            int ignite = fireOdds("igniteOdds", block), burn = fireOdds("burnOdds", block);
            if (ignite > 0 || burn > 0) {
                b.addProperty("ignite_odds", ignite);
                b.addProperty("burn_odds", burn);
            }
            if (block instanceof net.minecraft.world.level.block.DropExperienceBlock) { // its xpRange IntProvider, as JSON
                Field f = net.minecraft.world.level.block.DropExperienceBlock.class.getDeclaredField("xpRange");
                f.setAccessible(true);
                var range = (net.minecraft.util.valueproviders.IntProvider) f.get(block);
                b.addProperty("xp_range", net.minecraft.util.valueproviders.IntProviders.CODEC
                    .encodeStart(com.mojang.serialization.JsonOps.INSTANCE, range).getOrThrow().toString());
            }
            if (block.defaultBlockState().ignitedByLava()) b.addProperty("ignited_by_lava", true);
            if (block instanceof net.minecraft.world.level.block.WeatheringCopper w) { // WeatheringCopper: age and next stage
                b.addProperty("weather_age", w.getAge().ordinal());
                net.minecraft.world.level.block.WeatheringCopper.getNext(block)
                    .ifPresent(n -> b.addProperty("weathers_to", BuiltInRegistries.BLOCK.getKey(n).toString()));
            }
            if (block instanceof net.minecraft.world.level.block.SaplingBlock) { // its TreeGrower, by name
                Field f = net.minecraft.world.level.block.SaplingBlock.class.getDeclaredField("treeGrower");
                f.setAccessible(true);
                var grower = (net.minecraft.world.level.block.grower.TreeGrower) f.get(block);
                b.addProperty("tree_grower", net.minecraft.world.level.block.grower.TreeGrower.CODEC
                    .encodeStart(com.mojang.serialization.JsonOps.INSTANCE, grower).getOrThrow().getAsString());
            }
            if (block instanceof net.minecraft.world.level.block.MushroomBlock) { // the huge mushroom feature
                Field f = net.minecraft.world.level.block.MushroomBlock.class.getDeclaredField("feature");
                f.setAccessible(true);
                b.addProperty("grows_into", ((net.minecraft.resources.ResourceKey<?>) f.get(block)).identifier().toString());
            }
            b.addProperty("push_reaction", block.defaultBlockState().getPistonPushReaction().ordinal());
            for (BlockState st : block.getStateDefinition().getPossibleStates())
                if (st.getPistonPushReaction() != block.defaultBlockState().getPistonPushReaction())
                    System.err.println("WARNING: " + block + " has a per-state piston push reaction");
            // Redstone parameters: how long buttons stay pressed, what pressure plates feel.
            if (block instanceof net.minecraft.world.level.block.ButtonBlock) {
                Field f = net.minecraft.world.level.block.ButtonBlock.class.getDeclaredField("ticksToStayPressed");
                f.setAccessible(true);
                b.addProperty("redstone_param", f.getInt(block));
            }
            if (block instanceof net.minecraft.world.level.block.WeightedPressurePlateBlock) {
                Field f = net.minecraft.world.level.block.WeightedPressurePlateBlock.class.getDeclaredField("maxWeight");
                f.setAccessible(true);
                b.addProperty("redstone_param", f.getInt(block));
            }
            for (Class<?> c = block.getClass(); c != null && c != Object.class; c = c.getSuperclass()) {
                for (Field f : c.getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(f.getModifiers()) || f.getType() != net.minecraft.world.level.block.state.properties.BlockSetType.class) continue;
                    f.setAccessible(true);
                    var t = (net.minecraft.world.level.block.state.properties.BlockSetType) f.get(block);
                    if (block instanceof net.minecraft.world.level.block.PressurePlateBlock)
                        b.addProperty("redstone_param", t.pressurePlateSensitivity() == net.minecraft.world.level.block.state.properties.BlockSetType.PressurePlateSensitivity.MOBS ? 1 : 0);
                    if (t.canButtonBeActivatedByArrows()) b.addProperty("arrows_press", true);
                    if (!t.canOpenByHand()) b.addProperty("open_by_hand", false);
                }
            }
            if (block instanceof net.minecraft.world.level.block.FlowerPotBlock pot) // the plant in a potted block
                b.addProperty("potted", BuiltInRegistries.BLOCK.getKey(pot.getPotted()).toString());
            if (block instanceof net.minecraft.world.level.block.CandleBlock candle) // CandleCakeBlock.byCandle
                b.addProperty("candle_cake", BuiltInRegistries.BLOCK.getKey(net.minecraft.world.level.block.CandleCakeBlock.byCandle(candle).getBlock()).toString());
            if (block instanceof EntityBlock) {
                // Constructing block entities needs loaded registries; use the types' valid block sets.
                for (var type : BuiltInRegistries.BLOCK_ENTITY_TYPE) {
                    if (type.isValid(block.defaultBlockState())) {
                        b.addProperty("block_entity", BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(type).toString());
                        // What a fresh one saves (BlockEntity.saveWithoutMetadata), as SNBT.
                        try {
                            var be = ((EntityBlock) block).newBlockEntity(BlockPos.ZERO, block.defaultBlockState());
                            if (be != null) b.addProperty("block_entity_default", be.saveWithoutMetadata(lookup).toString());
                        } catch (Throwable e) { // (vaults need bound item components)
                            System.err.println("no default for " + block + ": " + e);
                        }
                        break;
                    }
                }
            }
            blocks.add(BuiltInRegistries.BLOCK.getKey(block).toString(), b);
        }
        root.add("blocks", blocks);

        Field wallBlock = StandingAndWallBlockItem.class.getDeclaredField("wallBlock");
        Field attachment = StandingAndWallBlockItem.class.getDeclaredField("attachmentDirection");
        wallBlock.setAccessible(true);
        attachment.setAccessible(true);
        JsonObject items = new JsonObject();
        for (Item item : BuiltInRegistries.ITEM) {
            JsonObject i = new JsonObject();
            i.addProperty("class", item.getClass().getSimpleName());
            if (item instanceof BlockItem bi) {
                i.addProperty("block", BuiltInRegistries.BLOCK.getKey(bi.getBlock()).toString());
                if (item instanceof StandingAndWallBlockItem) {
                    i.addProperty("wall_block", BuiltInRegistries.BLOCK.getKey((Block) wallBlock.get(item)).toString());
                    i.addProperty("attachment", ((Direction) attachment.get(item)).getSerializedName());
                }
            }
            if (item.getCraftingRemainder() != null) // Item.getCraftingRemainder (milk bucket -> bucket, ...)
                i.addProperty("craft_remainder", BuiltInRegistries.ITEM.getKey(item.getCraftingRemainder().item().value()).toString());
            if (!item.canFitInsideContainerItems()) i.addProperty("no_container", true); // shulker boxes, bundles
            items.add(BuiltInRegistries.ITEM.getKey(item).toString(), i);
        }
        root.add("items", items);

        // Enums used by item components: serialized name (Codec) and id (StreamCodec idMapper).
        String[] enumClasses = {
            "net.minecraft.world.item.DyeColor", "net.minecraft.world.item.Rarity",
            "net.minecraft.world.item.component.FireworkExplosion$Shape", "net.minecraft.world.entity.EquipmentSlot",
            "net.minecraft.world.entity.EquipmentSlotGroup", "net.minecraft.world.item.ItemUseAnimation",
            "net.minecraft.world.item.SwingAnimationType", "net.minecraft.world.entity.ai.attributes.AttributeModifier$Operation",
            "net.minecraft.world.item.component.ItemAttributeModifiers$Display$Type",
            "net.minecraft.world.item.component.MapPostProcessing", "net.minecraft.core.Direction",
            "net.minecraft.world.entity.animal.fox.Fox$Variant", "net.minecraft.world.entity.animal.fish.Salmon$Variant",
            "net.minecraft.world.entity.animal.parrot.Parrot$Variant", "net.minecraft.world.entity.animal.fish.TropicalFish$Pattern",
            "net.minecraft.world.entity.animal.cow.MushroomCow$Variant", "net.minecraft.world.entity.animal.rabbit.Rabbit$Variant",
            "net.minecraft.world.entity.animal.equine.Variant", "net.minecraft.world.entity.animal.equine.Llama$Variant",
            "net.minecraft.world.entity.animal.axolotl.Axolotl$Variant",
            "net.minecraft.core.component.BlockTransformer$DropStrategy", "net.minecraft.core.component.BlockTransformer$TransformParticle",
            "net.minecraft.core.component.BlockTransformer$TransformType",
        };
        JsonObject enums = new JsonObject();
        for (String name : enumClasses) {
            Class<?> cls = Class.forName(name);
            JsonArray values = new JsonArray();
            for (Object e : cls.getEnumConstants()) {
                JsonArray v = new JsonArray();
                v.add(e instanceof net.minecraft.util.StringRepresentable sr ? sr.getSerializedName() : ((Enum<?>) e).name().toLowerCase());
                v.add(enumId(cls, e));
                values.add(v);
            }
            enums.add(name.substring(name.lastIndexOf('.') + 1), values);
        }
        root.add("enums", enums);

        // NoteBlockInstrument: sound, isTunable, worksAboveNoteBlock (mob heads), hasCustomSound.
        JsonArray instruments = new JsonArray();
        for (var inst : net.minecraft.world.level.block.state.properties.NoteBlockInstrument.values()) {
            JsonObject i = new JsonObject();
            i.addProperty("name", inst.getSerializedName());
            i.addProperty("sound", inst.getSoundEvent().unwrapKey().map(k -> k.identifier().toString()).orElse(""));
            i.addProperty("tunable", inst.isTunable());
            i.addProperty("above", inst.worksAboveNoteBlock());
            i.addProperty("custom", inst.hasCustomSound());
            instruments.add(i);
        }
        root.add("instruments", instruments);

        // Attributes: default, range, whether clients get them, and the player's base values.
        var playerAttributes = net.minecraft.world.entity.ai.attributes.DefaultAttributes.getSupplier(net.minecraft.world.entity.EntityTypes.PLAYER);
        JsonObject attributes = new JsonObject();
        for (var holder : BuiltInRegistries.ATTRIBUTE.asHolderIdMap()) {
            var attr = holder.value();
            JsonObject a = new JsonObject();
            a.addProperty("default", attr.getDefaultValue());
            if (attr instanceof net.minecraft.world.entity.ai.attributes.RangedAttribute r) {
                a.addProperty("min", r.getMinValue());
                a.addProperty("max", r.getMaxValue());
            }
            a.addProperty("syncable", attr.isClientSyncable());
            if (playerAttributes.hasAttribute(holder)) a.addProperty("player_base", playerAttributes.getBaseValue(holder));
            attributes.add(BuiltInRegistries.ATTRIBUTE.getKey(attr).toString(), a);
        }
        root.add("attributes", attributes);

        // Attribute modifiers of mob effects at amplifier 0 (they scale with amplifier + 1).
        JsonObject effects = new JsonObject();
        for (var effect : BuiltInRegistries.MOB_EFFECT) {
            JsonArray mods = new JsonArray();
            effect.createModifiers(0, (attr, mod) -> {
                JsonObject m = new JsonObject();
                m.addProperty("attribute", attr.unwrapKey().orElseThrow().identifier().toString());
                m.addProperty("id", mod.id().toString());
                m.addProperty("amount", mod.amount());
                m.addProperty("operation", mod.operation().getSerializedName());
                mods.add(m);
            });
            effects.add(BuiltInRegistries.MOB_EFFECT.getKey(effect).toString(), mods);
        }
        root.add("effect_modifiers", effects);

        // MobEffectInstance.getParticleOptions (DATA_EFFECT_PARTICLES): the particle type and, for a
        // ColorParticleOption, its ARGB colour (ambient effects are fainter).
        JsonObject effectParticles = new JsonObject();
        Field colorField = net.minecraft.core.particles.ColorParticleOption.class.getDeclaredField("color");
        colorField.setAccessible(true);
        for (var holder : BuiltInRegistries.MOB_EFFECT.asHolderIdMap()) {
            JsonObject e = new JsonObject();
            for (boolean ambient : new boolean[] {false, true}) {
                var options = new net.minecraft.world.effect.MobEffectInstance(holder, 1, 0, ambient, true).getParticleOptions();
                JsonObject o = new JsonObject();
                o.addProperty("type", BuiltInRegistries.PARTICLE_TYPE.getKey(options.getType()).toString());
                if (options instanceof net.minecraft.core.particles.ColorParticleOption c) o.addProperty("color", colorField.getInt(c));
                else if (!(options instanceof net.minecraft.core.particles.SimpleParticleType))
                    System.err.println("WARNING: effect particle " + options + " is neither simple nor coloured");
                e.add(ambient ? "ambient" : "normal", o);
            }
            effectParticles.add(holder.unwrapKey().orElseThrow().identifier().toString(), e);
        }
        root.add("effect_particles", effectParticles);

        // Potion.getEffects: what drinking (or a splash, an arrow, a cloud of) each potion gives.
        JsonObject potions = new JsonObject();
        for (var potion : BuiltInRegistries.POTION) {
            JsonArray list = new JsonArray();
            for (var effect : potion.getEffects()) {
                JsonObject e = new JsonObject();
                e.addProperty("effect", effect.getEffect().unwrapKey().orElseThrow().identifier().toString());
                e.addProperty("duration", effect.getDuration());
                e.addProperty("amplifier", effect.getAmplifier());
                e.addProperty("ambient", effect.isAmbient());
                e.addProperty("visible", effect.isVisible());
                e.addProperty("show_icon", effect.showIcon());
                list.add(e);
            }
            potions.add(BuiltInRegistries.POTION.getKey(potion).toString(), list);
        }
        root.add("potions", potions);
        // Potion.name: the base name potion items are called by ("long_poison" -> "poison").
        JsonObject potionNames = new JsonObject();
        for (var potion : BuiltInRegistries.POTION) potionNames.addProperty(BuiltInRegistries.POTION.getKey(potion).toString(), potion.name());
        root.add("potion_names", potionNames);

        // Environment attributes clients get (EnvironmentAttribute.isSyncable).
        JsonArray syncedAttributes = new JsonArray();
        for (var attribute : BuiltInRegistries.ENVIRONMENT_ATTRIBUTE)
            if (attribute.isSyncable()) syncedAttributes.add(BuiltInRegistries.ENVIRONMENT_ATTRIBUTE.getKey(attribute).toString());
        root.add("synced_environment_attributes", syncedAttributes);

        // Entity types: size, category, tracking, the entity class and default attributes.
        JsonObject entityTypes = new JsonObject();
        for (var type : BuiltInRegistries.ENTITY_TYPE) {
            JsonObject t = new JsonObject();
            var dims = type.getDimensions();
            t.addProperty("category", type.getCategory().getName());
            t.addProperty("width", dims.width());
            t.addProperty("height", dims.height());
            t.addProperty("eye_height", dims.eyeHeight());
            t.addProperty("fixed", dims.fixed());
            // Every attachment point (EntityAttachments.attachments, unrotated), e.g. a camel's two seats.
            Field attachmentsField = net.minecraft.world.entity.EntityAttachments.class.getDeclaredField("attachments");
            attachmentsField.setAccessible(true);
            var attachmentMap = (java.util.Map<net.minecraft.world.entity.EntityAttachment, java.util.List<net.minecraft.world.phys.Vec3>>) attachmentsField.get(dims.attachments());
            for (var kind : new net.minecraft.world.entity.EntityAttachment[] {net.minecraft.world.entity.EntityAttachment.PASSENGER,
                    net.minecraft.world.entity.EntityAttachment.VEHICLE, net.minecraft.world.entity.EntityAttachment.NAME_TAG}) {
                JsonArray points = new JsonArray();
                for (var p : attachmentMap.get(kind)) {
                    JsonArray xyz = new JsonArray();
                    xyz.add(p.x); xyz.add(p.y); xyz.add(p.z);
                    points.add(xyz);
                }
                t.add(kind.name().toLowerCase(java.util.Locale.ROOT) + "_attachments", points);
            }
            t.addProperty("fire_immune", type.fireImmune());
            t.addProperty("summon", type.canSummon());
            t.addProperty("serialize", type.canSerialize());
            t.addProperty("spawn_far", type.canSpawnFarFromPlayer());
            t.addProperty("tracking_range", type.clientTrackingRange());
            t.addProperty("update_interval", type.updateInterval());
            t.addProperty("track_deltas", type.trackDeltas());
            t.addProperty("peaceful", type.isAllowedInPeaceful());
            t.addProperty("loot_table", type.getDefaultLootTable().map(k -> k.identifier().toString()).orElse(""));
            Field immune = net.minecraft.world.entity.EntityType.class.getDeclaredField("immuneTo");
            immune.setAccessible(true);
            t.addProperty("immune_to", ((net.minecraft.tags.TagKey<?>) immune.get(type)).location().toString());
            if (net.minecraft.world.entity.ai.attributes.DefaultAttributes.hasSupplier(type)) {
                var supplier = net.minecraft.world.entity.ai.attributes.DefaultAttributes.getSupplier((net.minecraft.world.entity.EntityType) type);
                JsonObject attrs = new JsonObject();
                for (var holder : BuiltInRegistries.ATTRIBUTE.asHolderIdMap())
                    if (supplier.hasAttribute(holder)) attrs.addProperty(holder.unwrapKey().orElseThrow().identifier().toString(), supplier.getBaseValue(holder));
                t.add("attributes", attrs);
            }
            entityTypes.add(BuiltInRegistries.ENTITY_TYPE.getKey(type).toString(), t);
        }
        root.add("entity_types", entityTypes);

        // MobCategory: spawn caps and despawning.
        JsonObject mobCategories = new JsonObject();
        for (var c : net.minecraft.world.entity.MobCategory.values()) {
            JsonObject m = new JsonObject();
            m.addProperty("max", c.getMaxInstancesPerChunk());
            m.addProperty("friendly", c.isFriendly());
            m.addProperty("persistent", c.isPersistent());
            m.addProperty("despawn_distance", c.getDespawnDistance());
            m.addProperty("no_despawn_distance", c.getNoDespawnDistance());
            mobCategories.add(c.getName(), m);
        }
        root.add("mob_categories", mobCategories);

        // Pose ids, and the per-pose sizes that don't come from the EntityType: LivingEntity's
        // sleeping box and Avatar.POSES (players).
        JsonObject poses = new JsonObject();
        for (var pose : net.minecraft.world.entity.Pose.values()) poses.addProperty(pose.getSerializedName(), pose.id());
        root.add("poses", poses);
        java.util.function.Function<net.minecraft.world.entity.EntityDimensions, JsonObject> dimsJson = d -> {
            JsonObject o = new JsonObject();
            o.addProperty("width", d.width());
            o.addProperty("height", d.height());
            o.addProperty("eye_height", d.eyeHeight());
            o.addProperty("fixed", d.fixed());
            return o;
        };
        JsonObject poseDims = new JsonObject();
        Field sleeping = net.minecraft.world.entity.LivingEntity.class.getDeclaredField("SLEEPING_DIMENSIONS");
        sleeping.setAccessible(true);
        poseDims.add("living_sleeping", dimsJson.apply((net.minecraft.world.entity.EntityDimensions) sleeping.get(null)));
        Field avatarPoses = net.minecraft.world.entity.Avatar.class.getDeclaredField("POSES");
        avatarPoses.setAccessible(true);
        JsonObject avatar = new JsonObject();
        for (var e : ((java.util.Map<net.minecraft.world.entity.Pose, net.minecraft.world.entity.EntityDimensions>) avatarPoses.get(null)).entrySet())
            avatar.add(e.getKey().getSerializedName(), dimsJson.apply(e.getValue()));
        poseDims.add("avatar", avatar);
        root.add("pose_dimensions", poseDims);

        // SynchedEntityData: every EntityDataAccessor field (its id and serializer id), by class.
        JsonObject serializers = new JsonObject();
        for (Field f : net.minecraft.network.syncher.EntityDataSerializers.class.getDeclaredFields()) {
            if (!java.lang.reflect.Modifier.isStatic(f.getModifiers()) || !net.minecraft.network.syncher.EntityDataSerializer.class.isAssignableFrom(f.getType())) continue;
            f.setAccessible(true);
            serializers.addProperty(f.getName(), net.minecraft.network.syncher.EntityDataSerializers.getSerializedId((net.minecraft.network.syncher.EntityDataSerializer<?>) f.get(null)));
        }
        root.add("entity_data_serializers", serializers);
        JsonObject entityData = new JsonObject();
        var accessorIds = new java.util.HashMap<Class<?>, java.util.List<Integer>>();
        var entityClasses = new java.util.ArrayList<Class<?>>();
        var jarUrl = net.minecraft.world.entity.Entity.class.getProtectionDomain().getCodeSource().getLocation();
        try (var jar = new java.util.jar.JarFile(new java.io.File(jarUrl.toURI()))) {
            var names = new java.util.ArrayList<String>();
            for (var en = jar.entries(); en.hasMoreElements(); ) {
                String n = en.nextElement().getName();
                if (n.startsWith("net/minecraft/") && n.endsWith(".class")) names.add(n);
            }
            java.util.Collections.sort(names);
            for (String n : names) {
                Class<?> cls;
                try {
                    cls = Class.forName(n.substring(0, n.length() - 6).replace('/', '.'), false, Extractor.class.getClassLoader());
                } catch (Throwable e) {
                    continue;
                }
                JsonObject fields = new JsonObject();
                var ids = new java.util.ArrayList<Integer>();
                try {
                    if (net.minecraft.world.entity.Entity.class.isAssignableFrom(cls)) entityClasses.add(cls);
                    for (Field f : cls.getDeclaredFields()) {
                        if (!java.lang.reflect.Modifier.isStatic(f.getModifiers()) || f.getType() != net.minecraft.network.syncher.EntityDataAccessor.class) continue;
                        f.setAccessible(true);
                        var acc = (net.minecraft.network.syncher.EntityDataAccessor<?>) f.get(null);
                        JsonArray a = new JsonArray();
                        a.add(acc.id());
                        a.add(net.minecraft.network.syncher.EntityDataSerializers.getSerializedId(acc.serializer()));
                        fields.add(f.getName(), a);
                        ids.add(acc.id());
                    }
                } catch (Throwable e) {
                    continue;
                }
                if (fields.size() > 0) {
                    String simple = cls.getName().substring(cls.getName().lastIndexOf('.') + 1);
                    if (entityData.has(simple)) System.err.println("WARNING: two classes named " + simple + " define entity data accessors");
                    entityData.add(simple, fields);
                    accessorIds.put(cls, ids);
                }
            }
        }
        // Along every entity class chain the accessor ids must be 0..n-1, each once; a gap or a
        // repeat means an accessor field was missed (or SynchedEntityData changed how it numbers).
        // n is how many values an entity of that class defines (SynchedEntityData.Builder's size).
        JsonObject entityDataCounts = new JsonObject();
        for (Class<?> cls : entityClasses) {
            var ids = new java.util.ArrayList<Integer>();
            for (Class<?> c = cls; c != null; c = c.getSuperclass()) ids.addAll(accessorIds.getOrDefault(c, java.util.List.of()));
            java.util.Collections.sort(ids);
            String simple = cls.getName().substring(cls.getName().lastIndexOf('.') + 1);
            if (entityDataCounts.has(simple) && entityDataCounts.get(simple).getAsInt() != ids.size())
                System.err.println("WARNING: two entity classes named " + simple + " with different entity data counts");
            entityDataCounts.addProperty(simple, ids.size());
            for (int i = 0; i < ids.size(); i++)
                if (ids.get(i) != i) {
                    System.err.println("WARNING: entity data ids of " + cls.getName() + " are not 0.." + (ids.size() - 1) + ": " + ids);
                    break;
                }
        }
        if (entityClasses.isEmpty()) System.err.println("WARNING: no entity classes found in the jar");
        root.add("entity_data", entityData);
        root.add("entity_data_counts", entityDataCounts);

        try (FileWriter out = new FileWriter(args[0])) {
            new GsonBuilder().create().toJson(root, out);
        }
        System.out.println("wrote " + args[0] + ": " + states.size() + " states, " + blocks.size() + " blocks, " + items.size() + " items");
    }

    static int fireOdds(String field, Block block) throws Exception {
        Field f = net.minecraft.world.level.block.FireBlock.class.getDeclaredField(field);
        f.setAccessible(true);
        return ((it.unimi.dsi.fastutil.objects.Object2IntMap<?>) f.get(net.minecraft.world.level.block.Blocks.FIRE)).getInt(block);
    }

    // The int an enum's StreamCodec writes (ByteBufCodecs.idMapper getter), else its ordinal.
    static int enumId(Class<?> cls, Object e) throws Exception {
        for (String m : new String[] {"getId", "id", "getPackedId", "get3DDataValue"}) {
            try {
                var method = cls.getDeclaredMethod(m);
                if (method.getReturnType() == int.class) {
                    method.setAccessible(true);
                    return (int) method.invoke(e);
                }
            } catch (NoSuchMethodException ignored) {
            }
        }
        try {
            Field f = cls.getDeclaredField("id");
            if (f.getType() == int.class) {
                f.setAccessible(true);
                return f.getInt(e);
            }
        } catch (NoSuchFieldException ignored) {
        }
        return ((Enum<?>) e).ordinal();
    }
}
