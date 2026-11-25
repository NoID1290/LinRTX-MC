package dev.linrtx.mc.mixin;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.linrtx.mc.compat.FlashbackCompat;
import net.irisshaders.iris.gl.uniform.UniformHolder;
import net.irisshaders.iris.gl.uniform.UniformUpdateFrequency;
import net.irisshaders.iris.uniforms.CommonUniforms;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

import java.util.function.BooleanSupplier;

/**
 * Prevents Iris shaderpacks (e.g. CineX, Camellia) from seeing {@code hideGUI == true}
 * during offline Flashback video exports, which would otherwise trigger still-image
 * F1 progressive accumulation over moving replay frames and smear dynamic lighting.
 */
@Mixin(value = CommonUniforms.class, remap = false)
public abstract class IrisUniformsMixin {
    @WrapOperation(
        method = "generalCommonUniforms",
        at = @At(
            value = "INVOKE",
            target = "Lnet/irisshaders/iris/gl/uniform/UniformHolder;uniform1b(Lnet/irisshaders/iris/gl/uniform/UniformUpdateFrequency;Ljava/lang/String;Ljava/util/function/BooleanSupplier;)Lnet/irisshaders/iris/gl/uniform/UniformHolder;"
        ),
        require = 0
    )
    private static UniformHolder linrtx$guardHideGuiForFlashback(
        UniformHolder instance,
        UniformUpdateFrequency freq,
        String name,
        BooleanSupplier value,
        Operation<UniformHolder> original
    ) {
        if ("hideGUI".equals(name) && value != null) {
            BooleanSupplier guarded = () -> !FlashbackCompat.isExporting() && value.getAsBoolean();
            return original.call(instance, freq, name, guarded);
        }
        return original.call(instance, freq, name, value);
    }
}
